"""
SPDX-FileCopyrightText: 2024 DESY and the Constellation authors
SPDX-License-Identifier: EUPL-1.2

This module provides the class for a Constellation Satellite.
"""

import threading
import time
import traceback
from concurrent.futures import Future
from queue import Empty
from typing import Any

import psutil

from . import __version__
from .base import ConstellationArgumentParser
from .chirp import CHIRPServiceIdentifier
from .chirpmanager import CHIRPManager, DiscoveredService, chirp_callback
from .chp import CHPRole
from .commandmanager import CommandReceiver, cscp_requestable
from .configuration import Configuration, ConfigurationGroup
from .error import debug_log, handle_error
from .heartbeatchecker import HeartbeatChecker
from .heartbeater import HeartbeatSender
from .monitoring import MonitoringSender
from .protocol.cscp1 import SatelliteState


class Satellite(
    MonitoringSender,
    CommandReceiver,
    CHIRPManager,
    HeartbeatSender,
    HeartbeatChecker,
):
    """Base class for a Constellation Satellite."""

    def __init_subclass__(cls, version=None, **kwargs):
        super().__init_subclass__(**kwargs)
        cls._satellite_version = version if version is not None else __version__

    def __init__(
        self,
        name: str,
        group: str,
        cmd_port: int,
        hb_port: int,
        mon_port: int,
        interface: list[str] | None,
    ):
        """Set up class attributes."""
        super().__init__(
            name=name,
            group=group,
            cmd_port=cmd_port,
            hb_port=hb_port,
            mon_port=mon_port,
            interface=interface,
        )

        # Set satellite version in case Satellite was not subclassed
        if not hasattr(self, "_satellite_version"):
            self._satellite_version = __version__

        self.log_satellite = self.get_logger("CTRL")

        self.run_identifier: str = ""
        self.run_degraded: bool = False
        self._config = Configuration()

        # give monitoring a chance to start up and catch early messages
        time.sleep(0.1)

        # Check whether the Satellite has a reconfigure state implemented.
        # If so, add the command to the list of available commands.
        if hasattr(self, "do_reconfigure"):
            self.add_cscp_command("reconfigure", allowed_states=[SatelliteState.ORBIT], unpack_list=False)

        # Register metric for announcing new run ids
        self.register_metric("RUN_ID", "", "Current run identifier. Updated when changed.", dynamic=False)
        self.register_metric("STATE", "", "Current satellite state. Updated when changed.", dynamic=False)
        self.register_scheduled_metric(
            "CPU_LOAD_AVG",
            "%",
            "CPU load average.",
            10,
            lambda: 100 * psutil.getloadavg()[0] / (psutil.cpu_count() or 1),
            dynamic=False,
        )
        self.register_scheduled_metric(
            "MEM_AVAIL",
            "MiB",
            "Available memory in Megabytes.",
            10,
            lambda: psutil.virtual_memory().available / 1024 / 1024,
            dynamic=False,
        )
        self.register_state_callback("telemetry", self._stat_state)

        # Add exception handling via threading.excepthook to allow the state
        # machine to reflect exceptions in the communication services threads.
        #
        # NOTE: This approach using a global state hook does not play well e.g.
        # with the default pytest configuration, however (see
        # https://github.com/pytest-dev/pytest/discussions/9193). Without
        # disabling the threadexception plugin, tests of the exception handling
        # will fail with pytest.
        threading.excepthook = self._thread_exception
        # greet
        self.log_satellite.info(f"Satellite {self.name}, version {__version__} ready to launch!")

    def _stat_state(self, state: SatelliteState) -> None:
        """Metric for the current satellite state"""
        self.stat("STATE", state.name)

    @debug_log
    @chirp_callback(CHIRPServiceIdentifier.HEARTBEAT)
    def _add_satellite_heartbeat(self, service: DiscoveredService) -> None:
        """Callback method registering satellite's heartbeat."""
        if service.alive:
            self.log_satellite.debug(f"Registering new host for heartbeats at {service.address}:{service.port}")
            self.register_heartbeat_host(service.host_uuid, "tcp://" + service.address + ":" + str(service.port))
        else:
            self.log_satellite.debug(f"Unregistering host for heartbeats at {service.address}:{service.port}")
            self.unregister_heartbeat_host(service.host_uuid)

    def run_satellite(self) -> None:
        """Main Satellite event loop with task handler-routine.

        This routine sequentially executes tasks queued by the CommandReceiver
        or the CHIRPManager. These tasks come in the form of callbacks to
        e.g. state transitions.

        """
        # set up background communication threads
        super()._add_com_thread()
        super()._start_com_threads()

        # register CHIRP services on offer and request heartbeats
        self.register_offer(CHIRPServiceIdentifier.CONTROL, self.cmd_port)
        self.register_offer(CHIRPServiceIdentifier.HEARTBEAT, self.hb_port)
        self.register_offer(CHIRPServiceIdentifier.MONITORING, self.mon_port)
        self.emit_offers()
        self.request(CHIRPServiceIdentifier.HEARTBEAT)

        while self._com_thread_evt and not self._com_thread_evt.is_set():
            try:
                # blocking call but with timeout to prevent deadlocks
                task = self.task_queue.get(block=True, timeout=0.5)
                callback = task[0]
                args = task[1]
                try:
                    self.log_satellite.trace(f"Executing {callback}")
                    callback(*args)
                except Exception as e:
                    # TODO consider whether to go into error state if anything goes wrong here
                    self.log_satellite.exception(
                        "Caught exception handling task '%s' with args '%s': %s",
                        callback,
                        args,
                        repr(e),
                    )
            except Empty:
                # Check for queue shutdown
                if getattr(self.task_queue, "_shutdown", False):
                    break

                # nothing to process
                time.sleep(0.01)

            except KeyboardInterrupt:
                # break line before logging to avoid broken line due to ctrl+c
                print()
                self.log_satellite.warning("Satellite caught KeyboardInterrupt, shutting down.")
                break

        # Call reentry function satellite
        self.reentry()

    @handle_error
    @debug_log
    def _heartbeat_interrupt(self, reason: str) -> None:
        try:
            self.log_satellite.debug("Attempting to interrupt")
            self._transition("interrupt", None, thread=False)
        except Exception:
            # Interrupt not allowed, continue
            pass

    def _mark_degraded(self, reason: str) -> None:
        if self.fsm.state in [SatelliteState.starting, SatelliteState.RUN] and not self.run_degraded:
            self.run_degraded = True
            self.log_satellite.warning("Marking run as degraded: %s", reason)

    # --------------------------- #
    # ----- satellite commands ----- #
    # --------------------------- #

    @handle_error
    @debug_log
    def _wrap_initialize(self, config: Configuration) -> str:
        """Wrapper for the 'initializing' transitional state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """
        # Verify that there are no running threads left. If there are and the
        # timeout is exceeded joining them, the raised TimeoutError exception
        # will take us into ERROR state.
        try:
            self._state_thread_evt.set()  # type: ignore[union-attr]
            self._state_thread_fut.result(2)  # type: ignore[union-attr]
        except AttributeError:
            # no threads left
            pass
        self._state_thread_evt = None
        self._state_thread_fut = None

        self._pre_initializing_hook(config)
        status_msg: str | None = self.do_initializing(config)
        if not isinstance(status_msg, str):
            status_msg = "Initialized"

        unused_keys = self._store_config(config)
        if unused_keys > 0:
            status_msg += f" ({unused_keys} unused keys)"

        return status_msg

    @debug_log
    def _pre_initializing_hook(self, config: Configuration) -> None:
        """Hook run before do_initializing() is called.

        Allows inheriting (core) classes to perform actions immediately before
        user code is executed.

        """
        # Reset dynamic metrics
        self.reset_metrics()

        # Read autonomy config
        config_autonomy = config.get_section("_autonomy", {})
        self.role = config_autonomy.get_enum(CHPRole, "role", CHPRole.DYNAMIC)
        self.max_heartbeat_interval = config_autonomy.get_int("max_heartbeat_interval", 30, min_val=0)

    @debug_log
    def do_initializing(self, config: Configuration) -> str | None:
        """Method for the device-specific code of 'initializing' transition.

        This should set configuration variables.

        """
        return "Initialized"

    @handle_error
    @debug_log
    def _wrap_launch(self, payload: Any) -> str:
        """Wrapper for the 'launching' transitional state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """
        self._pre_launching_hook()
        msg: str | None = self.do_launching()
        if not isinstance(msg, str):
            msg = "Launched"
        return msg

    @debug_log
    def _pre_launching_hook(self) -> None:
        """Hook run before do_launchingn() is called.

        Allows inheriting (core) classes to perform actions immediately before
        user code is executed.

        """
        pass

    @debug_log
    def do_launching(self) -> str | None:
        """Prepare Satellite for data acquisitions."""
        return "Launched"

    @handle_error
    @debug_log
    def _wrap_reconfigure(self, partial_config: Configuration) -> str:
        """Wrapper for the 'reconfigure' transitional state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """

        # reconfigure is not necessarily implemented; it is not in the this base
        # class to allow checking for the existence of the method to
        # determine the reaction to a `reconfigure` CSCP command.
        status_msg: str | None = self.do_reconfigure(partial_config)  # type: ignore[attr-defined]
        if not isinstance(status_msg, str):
            status_msg = "Reconfigured"

        unused_keys = self._update_config(partial_config)
        if unused_keys > 0:
            status_msg += f" ({unused_keys} unused keys)"

        return status_msg

    @handle_error
    @debug_log
    def _wrap_land(self, payload: Any) -> str:
        """Wrapper for the 'landing' transitional state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """
        msg: str | None = self.do_landing()
        if not isinstance(msg, str):
            msg = "Landed"
        return msg

    @debug_log
    def do_landing(self) -> str:
        """Return Satellite to Initialized state."""
        return "Landed"

    @handle_error
    @debug_log
    def _wrap_stop(self, payload: Any) -> str:
        """Wrapper for the 'stopping' transitional state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """
        # indicate to the current acquisition thread to stop
        if self._state_thread_evt:
            self._state_thread_evt.set()
        # wait for result, waiting until done
        # assert for mypy static type analysis
        assert isinstance(self._state_thread_fut, Future)
        res_run: str = self._state_thread_fut.result(timeout=None)
        self.log_satellite.debug("RUN thread finished, continue with STOPPING.")
        res: str = self.do_stopping()
        return f"{res_run}; {res}"

    @debug_log
    def do_stopping(self) -> str:
        """Stop the data acquisition."""
        return "Stopped"

    @handle_error
    @debug_log
    def _wrap_start(self, run_identifier: str) -> str:
        """Wrapper for the 'run' state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """
        self.run_degraded = False
        self.run_identifier = run_identifier
        self.log_satellite.info(f"Starting run '{run_identifier}'")
        msg: str | None = self.do_starting(run_identifier)
        if not isinstance(msg, str):
            msg = ""
        # emit run ID
        self.stat("RUN_ID", run_identifier)
        # allow inheriting classes to execute code just before do_run is called:
        self._pre_run_hook()
        # complete transitional state
        self.fsm.complete(msg)
        # continue to execute DAQ in this thread
        msg = self.do_run()
        if not isinstance(msg, str):
            msg = ""
        return msg

    @debug_log
    def _pre_run_hook(self) -> None:
        """Hook run immediately before do_run() is called.

        Intended for inheriting classes to inject code in between calls to
        do_starting() and do_run().

        """
        pass

    @debug_log
    def do_starting(self, run_identifier: str) -> str | None:
        """Final preparation for acquisition."""
        return "Started"

    def stop_requested(self) -> bool:
        """If the do_run loop should be stopped"""
        assert isinstance(self._state_thread_evt, threading.Event), "Transition thread Event not set up correctly"
        return self._state_thread_evt.is_set()

    @debug_log
    def do_run(self) -> str | None:
        """The acquisition event loop.

        This method will be started by the Satellite and run in a thread. It
        therefore needs to monitor the self.stop_running Event and close itself
        down if the Event is set.

        NOTE: This method is not inherently thread-safe as it runs in the
        context of the Satellite and can modify data accessible to the main
        thread. However, the state machine can effectively act as a lock and
        prevent competing access to the same objects while in RUNNING state as
        long as care is taken in the implementation.

        The state machine itself uses the RTC model by default (see
        https://python-statemachine.readthedocs.io/en/latest/processing_model.html?highlight=thread)
        which should make the transitions themselves safe.

        """
        while not self.stop_requested():
            time.sleep(0.2)
        return "Finished RUN"

    def failure(self, error_message: str) -> None:
        """Trigger satellite failure"""

        def failure_wrapper():
            self._transition("failure", error_message, thread=False)
            self.fsm.status = "Failure: " + error_message

        threading.Thread(target=failure_wrapper).start()

    @debug_log
    def _wrap_failure(self, payload: Any) -> str:
        """Wrapper for the 'ERROR' state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """
        try:
            # stop state thread
            if self._state_thread_evt:
                self._state_thread_evt.set()
                if self._state_thread_fut:
                    try:
                        self._state_thread_fut.result(timeout=1)
                    except TimeoutError:
                        self.log_satellite.error("Timeout while joining state thread, continuing.")
            res: str = self.fail_gracefully()
            return res
        # NOTE: we cannot have a non-handled exception disallow the state
        # transition to failure state!
        except Exception as e:
            self.log_satellite.exception(e)
            return "Exception caught during failure handling, see logs for details."

    @debug_log
    def fail_gracefully(self) -> str:
        """Method called when reaching 'ERROR' state."""
        return "Failed gracefully."

    @handle_error
    @debug_log
    def _wrap_interrupt(self, payload: Any) -> str:
        """Wrapper for the 'interrupting' transitional state of the FSM.

        This method performs the basic Satellite transition before passing
        control to the device-specific public method.

        """
        # indicate to the current acquisition thread to stop
        res_run: str = ""
        if self._state_thread_evt:
            self._state_thread_evt.set()
            # wait for result, will block until user code finishes
            # assert for mypy static type analysis
            assert isinstance(self._state_thread_fut, Future)
            res_run = self._state_thread_fut.result(timeout=None)
        self.log_satellite.debug("RUN thread finished, continue with INTERRUPTING.")
        res: str = self.do_interrupting()
        return f"{res_run}; {res}"

    @debug_log
    def do_interrupting(self) -> str:
        """Interrupt data acquisition and move to Safe state.

        Defaults to calling the stop and land handlers.
        """
        self.do_stopping()
        self.do_landing()
        return "Interrupted"

    def _store_config(self, config: Configuration) -> int:
        # Remove unused entries
        unused_keys = config._remove_unused_entries()
        if unused_keys:
            self.log.warning(f"{len(unused_keys)} keys of the configuration were not used: {unused_keys}")

        # Store new configuration
        self._config = config

        # Log config
        self.log.info(f"Configuration:{self._config.to_string(ConfigurationGroup.USER)}")
        self.log.debug(f"Configuration:{self._config.to_string(ConfigurationGroup.INTERNAL)}")

        return len(unused_keys)

    def _update_config(self, partial_config: Configuration) -> int:
        # Remove unused entries
        unused_keys = partial_config._remove_unused_entries()
        if unused_keys:
            raise RuntimeError(f"{len(unused_keys)} keys of the configuration were not used: {unused_keys}")

        # Update configuration
        self._config._update(partial_config)

        # Log config
        self.log.info(f"Configuration:{self._config.to_string(ConfigurationGroup.USER)}")
        self.log.debug(f"Configuration:{self._config.to_string(ConfigurationGroup.INTERNAL)}")

        return len(unused_keys)

    def _thread_exception(self, args: Any) -> None:
        """Handle exceptions in threads.

        Change state to FAULT.

        Intended to be installed as threading.excepthook.

        """
        tb = (
            "Traceback (most recent call last):\n"
            + "".join(traceback.format_tb(args.exc_traceback))
            + f"{args.exc_type.__name__}: {args.exc_value}"
        )
        self.log_satellite.critical(
            f"{args.exc_type.__name__} in {args.thread._name}: {args.exc_value}",
            extra={"traceback": tb},
        )
        # change internal state
        err_msg = f"Thread {args.thread} failed. Caught exception {args.exc_type} with value {args.exc_value}."
        self.fsm.failure(err_msg)
        self._wrap_failure(err_msg)

    # -------------------------- #
    # ----- device methods ----- #
    # -------------------------- #

    @cscp_requestable()
    def get_version(self) -> tuple[str, Any, dict[str, Any]]:
        """Get Satellite version."""
        return self._satellite_version, None, {}

    @cscp_requestable()
    def get_cnstln_version(self) -> tuple[str, Any, dict[str, Any]]:
        """Get Constellation version."""
        return __version__, None, {}

    @cscp_requestable()
    def get_run_id(self) -> tuple[str, Any, dict[str, Any]]:
        """Get current/last known run identifier."""
        return self.run_identifier, None, {}

    @cscp_requestable()
    def get_config(self) -> tuple[str, Any, dict[str, Any]]:
        """Get current satellite configuration."""
        cfg_dict = self._config._dictionary
        return "Dictionary attached in payload", cfg_dict, {}

    @cscp_requestable([SatelliteState.NEW, SatelliteState.INIT, SatelliteState.SAFE, SatelliteState.ERROR])
    def shutdown(self) -> tuple[str, Any, dict[str, Any]]:
        """Queue the Satellite's reentry."""
        self.log_satellite.status("Satellite on reentry course for self-destruction")

        def transition_wrapper(self, target: str):
            getattr(self.fsm, target)(f"{target.capitalize()} requested")
            self._start_transition(getattr(self, f"_wrap_{target}"), None)

        # Go safely back to INIT state
        try:
            if self.fsm.state == SatelliteState.RUN:
                transition_wrapper(self, "stop")
                transition_wrapper(self, "land")
            if self.fsm.state == SatelliteState.ORBIT:
                transition_wrapper(self, "land")
        except Exception:
            pass

        # Shut down queue which triggers program exit
        setattr(self.task_queue, "_shutdown", True)  # noqa: B010

        return f"{self.name} queued for reentry", None, {}


# -------------------------------------------------------------------------


class SatelliteArgumentParser(ConstellationArgumentParser):
    """Customized Argument parser providing common Satellite options."""

    def __init__(self, *args: Any, version: str | None = None, **kwargs: Any):
        super().__init__(*args, **kwargs)
        self.network.add_argument(
            "--cmd-port",
            "--command-port",
            "--cscp",
            type=int,
            help="The port to listen on for commands sent via the "
            "Constellation Satellite Control Protocol. "
            "A random port will be selected if none is specified.",
        )
        self.network.add_argument(
            "--mon-port",
            "--monitoring-port",
            "--cmdp",
            type=int,
            help="The port to provide data via the "
            "Constellation Monitoring Distribution Protocol. "
            "A random port will be selected if none is specified.",
        )
        self.network.add_argument(
            "--hb-port",
            "--heartbeat-port",
            "--chp",
            type=int,
            help="The port for sending heartbeats via the "
            "Constellation Heartbeat Protocol. "
            "A random port will be selected if none is specified.",
        )
        if version is not None and hasattr(self.version_action, "version"):
            vversion = f"v{version}" if version[0].isdigit() else version
            self.version_action.version = f"Satellite {vversion}, " + self.version_action.version  # type: ignore
