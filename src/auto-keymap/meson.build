auto_xkb = dependency('xkbcommon', required: false)
auto_wayland = dependency('wayland-client', required: false)
wayland_keymap_enabled = auto_wayland.found() and auto_xkb.found()
wayland_keymap_args = ['-DTD_HAVE_WAYLAND_KEYMAP=' + (wayland_keymap_enabled ? '1' : '0')]
wayland_keymap_deps = wayland_keymap_enabled ? [auto_wayland] : []

auto_keymap_deps = auto_xkb.found() ? [auto_xkb] : []
auto_keymap_lib = static_library('td-auto-keymap', 'auto-keymap.cpp',
  cpp_args: ['-DTD_HAVE_AUTO_KEYMAP=' + (auto_xkb.found() ? '1' : '0')],
  dependencies: auto_keymap_deps)
auto_keymap_dep = declare_dependency(link_with: auto_keymap_lib,
  dependencies: auto_keymap_deps)

install_system_xkb = host_machine.system() == 'linux' and get_option('system_xkb')
if install_system_xkb
  xkb_extensions = get_option('datadir') / 'xkeyboard-config.d'
  if auto_xkb.found()
    xkb_extensions = auto_xkb.get_variable(pkgconfig: 'xkb_unversioned_extensions_path',
      default_value: xkb_extensions)
  endif
  install_subdir('../../data/xkb/trongdong', install_dir: xkb_extensions)
endif

if auto_xkb.found()
  xkb_registry = dependency('xkbregistry', required: install_system_xkb)
  if xkb_registry.found()
    auto_keymap_cli = executable('td-keymap', ['cli.cpp', 'install.cpp'],
      dependencies: [auto_keymap_dep, xkb_registry], install: install_system_xkb)
  endif
  auto_keymap_test = executable('td-auto-keymap-test',
    ['../../tests/auto-keymap.cpp', '../daemon/wayland-keymap-monitor.cpp', '../ebpf/keymap-c.c'],
    include_directories: include_directories('..', '../daemon'),
    cpp_args: wayland_keymap_args,
    dependencies: [auto_keymap_dep] + wayland_keymap_deps)
  test('native-auto-keymap', auto_keymap_test)
  if xkb_registry.found()
    test('native-auto-keymap-cli', find_program('sh'),
      args: [files('../../tests/auto-keymap-cli.sh'), auto_keymap_cli, auto_keymap_test])
  endif
endif
