# SPDX-FileCopyrightText: 2026 DESY and the Constellation authors
# SPDX-License-Identifier: CC0-1.0

if not get_option('satellite_nextcloud_talk')
  subdir_done()
endif

# cpr might require curl and openssl, disable test and unnecessary features in case fallback is used
dependency('openssl', include_type: 'system', default_options: ['default_library=static', 'warning_level=0', 'werror=false'])
dependency('libcurl', include_type: 'system', default_options: [
  'tool=disabled',
  'tests=disabled',
  'unittests=disabled',
  'brotli=disabled',
  'cookies=disabled',
  'doh=disabled',
  'form-api=disabled',
  'getoptions=disabled',
  'gsasl=disabled',
  'libz=disabled',
  'mime=disabled',
  'netrc=disabled',
  'parsedate=disabled',
  'progress-meter=disabled',
  'psl=disabled',
  'sspi=disabled',
  'zstd=disabled',
  'aws=disabled',
  'basic-auth=disabled',
  'bearer-auth=disabled',
  'digest-auth=disabled',
  'kerberos-auth=disabled',
  'negotiate-auth=disabled',
  'gss-api=disabled',
  'ntlm=disabled',
  'ssh=disabled',
  'ssl=enabled',
  'dict=disabled',
  'file=disabled',
  'ftp=disabled',
  'gopher=disabled',
  'imap=disabled',
  'ldap=disabled',
  'ldaps=disabled',
  'mqtt=disabled',
  'pop3=disabled',
  'rtmp=disabled',
  'rtsp=disabled',
  'smb=disabled',
  'smtp=disabled',
  'telnet=disabled',
  'tftp=disabled',
  'default_library=static',
  'warning_level=0',
  'werror=false',
])
cpr_dep = dependency('cpr', include_type: 'system', default_options: ['tests=disabled', 'default_library=static', 'warning_level=0', 'werror=false'])

satellite_type = 'NextcloudTalk'

satellite_sources = files(
  'NextcloudTalkSatellite.cpp',
)

satellite_dependencies = [listener_dep, cpr_dep]

satellites_to_build += [[satellite_type, satellite_sources, satellite_dependencies]]
