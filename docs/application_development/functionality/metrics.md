# Sending Metrics

Telemetry can be used to distribute run-time information on a satellite to listeners in the Constellation.
The individual bits of information are called *metrics*, which have to be registered to the satellite. Upon registration,
the list of available metrics is emitted as notification to any listener in the Constellation.

Metrics registered in the constructor of a satellite are referred to as *static metrics*, while any metric registered over
the course of operating a satellite, e.g. during the {bdg-secondary}`initializing` transition, is considered a *dynamic
metric*. Dynamic metrics are automatically unregistered before any {bdg-secondary}`initializing` transition and can therefore
be used to register user-defined metrics e.g. via the satellite configuration.

```{seealso}
The basic concepts behind metrics and telemetry in Constellation are described in the
[*Telemetry* chapter of the operator guide](../../operator_guide/concepts/telemetry.md).
```

## Triggered & Timed Metrics

Metrics can either be sent in regular time intervals as so-called *timed metrics*, or just on every occasion a specific
trigger method is called, for example when a target file path is updated. The latter are referred to as *triggered metrics*.
It should be noted that timed metrics can still be triggered manually if desired.


## Registering Metrics

Metrics have to be registered before use, and their registration call differs depending on their type:

::::{tab-set}
:::{tab-item} C++
:sync: cxx

Registering a triggered metric:

```cpp
register_metric("NAME", "unit", "description");
```

Registering a timed metric from a lambda:

```cpp
register_timed_metric("NAME", "unit", "description", 10s,
                      [this]() -> std::optional<double> {
    return allowed_to_get_metric() ? std::optional(get_metric_value()) : std::nullopt;
});
```

The lambda can return either the value directly, or an optional, where the empty value means that the metric can currently
not be sent. To limit the metric to be send in specific states, they can be specified upon registering the metric:

```cpp
register_timed_metric("NAME", "unit", "description", 10s,
                      {CSCP::State::ORBIT, CSCP::State::RUN},
                      [this]() { return get_metric_value(); }
);
```

:::
:::{tab-item} Python
:sync: python

Registering a triggered metric:

```python
self.register_metric("NAME", "unit", "description")
```

Registering a timed metric with a function:

```python
self.register_scheduled_metric("NAME", "unit", "description", interval, self.get_metric_value)
```

If the registered callback returns `None` the metric is not sent.

```{caution}
When metrics are registered in the initializer of a satellite, it is a static metric for which `dynamic=False` needs passed to the registration method.
```

Alternatively, a metric can also be registered via the `schedule_metric` function decorator, taking the metric unit and the
time interval between emissions as arguments:

```python
@schedule_metric("A", 10)
def current(self) -> float | None:
    """The current as measured by the power supply."""
    if self.device.can_read_current():
        return self.device.get_current()
    return None
```

When using the decorator, the name of the metric is obtained from the function name and the description from the doc string.
Also in this case the metric is not emitted if the function call returns `None`.

```{attention}
It should be noted that any scheduled metrics are by default retrieved in all states except the {bdg-secondary}`NEW`,
{bdg-secondary}`initializing`, {bdg-secondary}`reconfiguring` and {bdg-secondary}`ERROR` state.
In both the decorator and the registration function an optional `allowed_states` parameter can be passed to change this.
```

:::
::::

## Sending Triggered Metrics

Triggered metrics are only updated and emitted upon calls to the `stat` macros.

::::{tab-set}
:::{tab-item} C++
:sync: cxx

The Constellation C++ Satellite library provides several helper macros to send triggered metrics given certain conditions.

Sending a metric with the current value:

```cpp
STAT("NAME", current_value);
```

Sending a metric if a condition is satisfied:

```cpp
STAT_IF("NAME", current_value, my_condition > 2.0)
```

Sending a metric only every *nth* call to the macro:

```cpp
STAT_NTH("NAME", current_value, 1000)
```

Sending a metric *at most* every *N* seconds:

```cpp
STAT_T("NAME", current_value, 5)
```

```{seealso}
More details on the available macros can be found in the [framework reference](../../framework_reference/cxx/core/metrics.md).
```

:::
:::{tab-item} Python
:sync: python

This metric can then be sent using the `stat` method:

```python
self.stat("NAME", self.get_metric_value())
```

:::
::::
