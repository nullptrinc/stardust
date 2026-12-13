# Stardust: a declarative UI framework in the spirit of BlackBerry Cascades.
project('stardust', 'cpp', 'c',
  license: 'MIT',
  version: '0.2',
  default_options: ['cpp_std=c++20', 'warning_level=2', 'buildtype=release'])

ui_cpp_args = ['-Wno-unused-parameter', '-Wno-missing-field-initializers']
prefix = get_option('prefix')
# Qt and friends in a private prefix (e.g. /opt/starry/lib) need an rpath.
rpath = prefix in ['/usr', '/usr/local'] ? '' : prefix / get_option('libdir')
math = meson.get_compiler('cpp').find_library('m', required: false)
wayland_scanner = find_program('wayland-scanner', native: true)
constellation_dep = dependency('constellation')

wayland_protocols = dependency('wayland-protocols')
xdg_shell_xml = wayland_protocols.get_variable('pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml'
xdg_shell_code = custom_target('xdg-shell-protocol.c',
  input: xdg_shell_xml, output: 'xdg-shell-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
xdg_shell_client = custom_target('xdg-shell-client-protocol.h',
  input: xdg_shell_xml, output: 'xdg-shell-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])

text_xml = wayland_protocols.get_variable('pkgdatadir') / 'unstable/text-input/text-input-unstable-v3.xml'
text_code = custom_target('text-input-protocol.c',
  input: text_xml, output: 'text-input-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
text_client = custom_target('text-input-client-protocol.h',
  input: text_xml, output: 'text-input-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])

ui_deps = [
  dependency('wayland-client'),
  dependency('wayland-egl'),
  dependency('egl'),
  dependency('glesv2'),
  dependency('freetype2'),
  dependency('threads'),
  math,
]

ui_core = static_library('stardust-core',
  'core/bridge.cpp', 'core/tree.cpp', 'core/renderer.cpp', 'core/core.cpp',
  xdg_shell_code, xdg_shell_client, text_code, text_client,
  dependencies: ui_deps,
  cpp_args: ui_cpp_args)

ui_core_dep = declare_dependency(
  link_with: ui_core,
  include_directories: include_directories('core'),
  dependencies: ui_deps)

executable('stardust-demo', 'demo/demo.cpp',
  dependencies: ui_core_dep,
  cpp_args: ui_cpp_args,
  install_rpath: rpath,
  install: true)

# QML front end: the QtQml engine as the language, Stardust for everything else.
qt6 = import('qt6')
qt6_dep = dependency('qt6', modules: ['Core', 'Qml'], method: 'pkg-config', required: false)
if qt6_dep.found()
  # moc follows Qt's own includes from the directory above QtQml/. pkg-config
  # drops that directory as a system path and moc knows nothing of a cross
  # sysroot, so name it: the sysroot from the cross file plus Qt's includedir.
  qt_includedir = meson.get_external_property('sys_root', '') + dependency('Qt6Core',
    method: 'pkg-config').get_variable(pkgconfig: 'includedir')
  system_dir = prefix == '/usr' ? '/private/system' : prefix / 'private/system'
  sounds = system_dir / 'FocusMultimedia/Sound/Ringtones'
  sync_tracks = system_dir / 'FocusTactile/CoreSync/Multimedia/Ringtones'
  tactile_moc = qt6.compile_moc(headers: ['LunarTactile/FocusTactile.h', 'qml/constellation-qml.h'],
    dependencies: qt6_dep, extra_args: ['-I' + qt_includedir])
  tactile = static_library('LunarTactile', 'LunarTactile/FocusTactile.cpp', 'LunarTactile/Ahap.cpp', 'LunarTactile/Ltac.cpp',
    'qml/constellation-qml.cpp', tactile_moc, dependencies: [qt6_dep, constellation_dep],
    cpp_args: ui_cpp_args + ['-DLTAC_RINGTONES="' + sync_tracks + '"', '-DLTAC_LIBRARY="' + (prefix / get_option('datadir') / 'stardust/tactile') + '"'], install: true)
  ltac_exe = executable('ltac', 'LunarTactile/main.cpp', link_with: tactile,
    dependencies: [qt6_dep, constellation_dep], install: true, install_rpath: rpath)
  if not meson.is_cross_build()
    test('LTAC', find_program('python3'), args: [files('tests/ltac.py'), ltac_exe,
      meson.current_source_dir() / 'LunarTactile/library'])
  endif
  install_data('LunarTactile/library/rhythm.ltac', 'LunarTactile/library/glide.ltac',
    install_dir: get_option('datadir') / 'stardust/tactile')
  install_subdir('LunarTactile/library', strip_directory: true,
    exclude_files: ['rhythm.ltac', 'glide.ltac'], install_dir: sync_tracks)
  install_subdir('FocusMultimedia/Ringtones', strip_directory: true, install_dir: sounds)
  executable('tactile-live-test', 'tests/tactile-live.cpp', link_with: tactile,
    dependencies: [qt6_dep, constellation_dep], install: false)
  executable('tactile-ahap-test', 'tests/tactile-ahap.cpp', link_with: tactile,
    dependencies: [qt6_dep, constellation_dep], install: false)
  executable('tactile-test', 'tests/tactile.cpp', link_with: tactile,
    dependencies: [qt6_dep, constellation_dep], install: false)
  install_headers('LunarTactile/FocusTactile.h', subdir: 'LunarTactile')
  import('pkgconfig').generate(tactile, name: 'LunarTactile',
    description: 'Lunar haptic pattern and player API', version: '1.3.0',
    requires: ['Qt6Core', 'Qt6Qml', 'constellation'])
  qml_moc = qt6.compile_moc(headers: ['qml/stardust.h', 'qml/theme.h', 'FocusMultimedia/Ringtone.h'],
    dependencies: qt6_dep, extra_args: ['-I' + qt_includedir])
  executable('stardust', 'qml/main.cpp', 'qml/stardust.cpp', 'qml/theme.cpp', 'FocusMultimedia/Ringtone.cpp', qml_moc,
    link_with: tactile,
    dependencies: [ui_core_dep, qt6_dep, constellation_dep, dependency('libpng')],
    cpp_args: ui_cpp_args + ['-DRINGTONE_DIR="' + sounds + '"'],
    install_rpath: rpath,
    install: true)
  install_data('qml/demo.qml', 'qml/lunar.qml', install_dir: get_option('datadir') / 'stardust' / 'examples')
endif
