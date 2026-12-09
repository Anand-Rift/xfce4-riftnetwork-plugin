project('xfce4-riftcombined-plugin', 'c',
  version: '0.4.0',
  meson_version: '>=0.60',
  default_options: ['c_std=gnu11', 'warning_level=2', 'buildtype=release'])

add_project_arguments('-Wno-unused-parameter', '-Wno-missing-field-initializers', language: 'c')

gtk   = dependency('gtk+-3.0', version: '>=3.24')
panel = dependency('libxfce4panel-2.0', version: '>=4.18')
util  = dependency('libxfce4util-1.0')
nm    = dependency('libnm', version: '>=1.24')
layer = dependency('gtk-layer-shell-0', required: get_option('wayland'))
m     = meson.get_compiler('c').find_library('m')

if layer.found()
  add_project_arguments('-DHAVE_GTK_LAYER_SHELL', language: 'c')
endif

shared_module('riftcombined',
  'src/plugin.c', 'src/popup.c', 'src/config.c', 'src/wifi.c', 'src/bluetooth.c',
  dependencies: [gtk, panel, util, nm, layer, m],
  name_prefix: 'lib',
  gnu_symbol_visibility: 'hidden',
  install: true,
  install_dir: get_option('libdir') / 'xfce4' / 'panel' / 'plugins')

install_data('data/riftcombined.desktop',
  'data/riftcombined-wifi.desktop',
  'data/riftcombined-bluetooth.desktop',
  install_dir: get_option('datadir') / 'xfce4' / 'panel' / 'plugins')
