# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
#
# SPDX-License-Identifier: GPL-3.0-or-later
project('trongdong', 'c', 'cpp', version : '0.1.0', meson_version : '>=1.3',
  default_options : ['cpp_std=c++20', 'buildtype=release', 'b_ndebug=false'])
is_android = host_machine.system() == 'android'
if is_android
  subdir('android')
else
  subdir('src/auto-keymap')
  fcitx = dependency('Fcitx5Core', version: '>=5.1.2', required: get_option('fcitx5'))
endif
if fcitx.found()
  bc = subproject('bronzecore', default_options: ['default_library=static', 'b_staticpic=true'])
  bc_dep = bc.get_variable('bronzecore_dep')
  bc_dictionary = bc.get_variable('common_dictionary')
  bc_dictionary_license = bc.get_variable('common_dictionary_notices')[1]
  adir = get_option('fcitx_addon_dir')
  if adir == ''
    adir = get_option('libdir') / 'fcitx5'
  endif
  ddir = get_option('fcitx_data_dir')
  if ddir == ''
    ddir = get_option('datadir') / 'fcitx5'
  endif
  if is_android or get_option('bundled_utf8proc')
    unicode = subproject('utf8proc').get_variable('utf8proc_dep')
  else
    unicode = dependency('libutf8proc')
  endif
  td_sys_deps = [dependency('threads')]
  foreach dep : ['dl', 'm']
    td_sys_deps += meson.get_compiler('cpp').find_library(dep, required: false)
  endforeach
  ebpf_enabled = false
  ebpf_opt = get_option('ebpf')
  if ebpf_opt.allowed() and host_machine.system() == 'linux'
    libbpf = dependency('libbpf', required: false)
    xcb = dependency('xcb', required: false)
    xcb_xinput = dependency('xcb-xinput', required: false)
    xcb_xtest = dependency('xcb-xtest', required: false)
    bpf_clang = find_program('clang', 'clang-21', 'clang-20', 'clang-19', 'clang-18',
                             'clang-17', required: false)
    ebpf_enabled = libbpf.found() and xcb.found() and xcb_xinput.found() and xcb_xtest.found() and bpf_clang.found()
  endif
  uinput_enabled = false
  uinput_opt = get_option('uinput')
  if host_machine.system() == 'linux' and uinput_opt.allowed()
    uinput_enabled = wayland_keymap_enabled and host_machine.cpu_family() in ['x86_64', 'aarch64', 'riscv64']
  endif
  if uinput_opt.enabled() and not uinput_enabled
    error('uinput requires Linux, Wayland client headers, and libxkbcommon')
  endif
  td_feature_args = ['-DTD_WITH_EBPF=' + (ebpf_enabled ? '1' : '0'),
    '-DTD_WITH_UINPUT=' + (uinput_enabled ? '1' : '0')]
  td_includes = [include_directories('src', 'src/policy')]
  if ebpf_enabled
    td_includes += [include_directories('src/ebpf')]
  endif
  policy_sources = files(
    'src/policy/backspace.cpp',
    'src/policy/canonical.cpp',
    'src/policy/codec.cpp',
    'src/policy/completion.cpp',
    'src/policy/cold_start.cpp',
    'src/policy/configure.cpp',
    'src/policy/dictionary.cpp',
    'src/policy/echo.cpp',
    'src/policy/keymap.cpp',
    'src/policy/lexicon.cpp',
    'src/policy/plan.cpp',
    'src/policy/profiles.cpp',
    'src/policy/reopen.cpp',
    'src/policy/runtime.cpp',
    'src/policy/segment.cpp',
    'src/policy/snapshot.cpp',
    'src/policy/state.cpp',
    'src/policy/step.cpp',
    'src/policy/word.cpp',
    'src/policy/word_file.cpp',
    'src/policy/runtime_c.cpp',
  )
  addon_sources = files(
    'src/config/app_profiles.cpp',
    'src/config/settings.cpp',
    'src/config/custom_keymap.cpp',
    'src/config/lexicon_editor.cpp',
    'src/config/dictionary_editor.cpp',
    'src/android/editors.cpp',
    'src/fcitx/config_dialogs.cpp',
    'src/fcitx/addon.cpp',
    'src/fcitx/status_icon.cpp',
    'src/ui/language.cpp',
    'src/fcitx/context.cpp',
    'src/fcitx/delivery.cpp',
    'src/fcitx/delivery_preedit.cpp',
    'src/fcitx/delivery_surrounding.cpp',
    'src/fcitx/delivery_ui.cpp',
    'src/fcitx/echo_queue.cpp',
    'src/fcitx/events.cpp',
    'src/fcitx/factory.cpp',
    'src/fcitx/keys.cpp',
    'src/fcitx/map_menu.cpp',
    'src/fcitx/preference_menu.cpp',
    'src/fcitx/menus.cpp',
    'src/fcitx/log.cpp',
  )
  dict_gui_opt = get_option('dictionary_gui')
  dict_gui = false
  if not is_android and dict_gui_opt.allowed()
    dict_qt = dependency('qt6', modules: ['Widgets', 'DBus'], required: dict_gui_opt)
    dict_widgets = dependency('Fcitx5Qt6WidgetsAddons', method: 'cmake',
      modules: ['Fcitx5Qt6::WidgetsAddons'], required: dict_gui_opt)
    dict_gui = dict_qt.found() and dict_widgets.found()
  endif
  if dict_gui
    subdir('src/ui/dictionary')
  endif
  td_config_args = td_feature_args + ['-DTD_WITH_DICTIONARY_GUI=' + (dict_gui ? '1' : '0')]
  td_addon_args = td_config_args
  if ebpf_enabled
    addon_sources += files('src/ebpf/client.cpp')
    daemon_path = join_paths(get_option('prefix'), get_option('bindir'), 'trongdongd')
    td_addon_args += ['-DTD_EBPF_DAEMON_PATH="' + daemon_path + '"']
  endif
  td_uinput_deps = []
  if uinput_enabled
    td_uinput_deps = wayland_keymap_deps + [auto_xkb]
    uinputd_path = get_option('prefix') / get_option('bindir') / 'td-uinputd'
    td_uinput_args = ['-DTD_UINPUT_DAEMON_PATH="' + uinputd_path + '"',
      '-DTD_UINPUT_FCITX_PATH="' + get_option('fcitx5_executable') + '"']
    addon_sources += files('src/uinput/client.cpp', 'src/uinput/backend.cpp', 'src/uinput/routes.cpp',
      'src/daemon/wayland-keymap-monitor.cpp')
    td_addon_args += td_uinput_args + wayland_keymap_args
    executable('td-uinputd', ['src/uinput/daemon.cpp', 'src/uinput/device.cpp'],
      include_directories: include_directories('src'), cpp_args: td_uinput_args,
      install: true)
    td_uinput_test = executable('td-uinput-test',
      ['tests/uinput.cpp', 'src/uinput/routes.cpp', 'src/uinput/device.cpp'],
      include_directories: include_directories('src'),
      dependencies: auto_keymap_dep, cpp_args: ['-UNDEBUG'])
    test('native-uinput-routes-and-sandbox', td_uinput_test)
  endif
  td_policy = static_library('td-policy', policy_sources,
    include_directories: td_includes,
    # The policy core is frontend-neutral.  Keep Fcitx5 on the addon target;
    # policy only needs BronzeCore and Unicode normalization.
    dependencies: [bc_dep, unicode], cpp_args: td_feature_args,
    gnu_symbol_visibility: 'hidden', pic: true)
  ibus_opt = get_option('ibus')
  ibus_dep = dependency('ibus-1.0', required: ibus_opt)
  if ibus_dep.found()
    ibus_sources = files('src/ibus/engine.c', 'src/ibus/main.c',
      'src/frontend/delivery_bridge.cpp')
    ibus_args = td_feature_args
    ibus_deps = [ibus_dep, bc_dep, unicode]
    if ebpf_enabled
      ibus_sources += files('src/ebpf/client.cpp')
      ibus_args += ['-DTD_EBPF_DAEMON_PATH="' + daemon_path + '"']
      ibus_deps += td_sys_deps
    endif
    if uinput_enabled
      ibus_sources += files('src/uinput/backend.cpp', 'src/uinput/standalone.cpp',
        'src/uinput/routes.cpp', 'src/daemon/wayland-keymap-monitor.cpp')
      ibus_args += td_uinput_args + wayland_keymap_args
      ibus_deps += td_uinput_deps
    endif
    executable('td-ibus', ibus_sources,
      include_directories: td_includes,
      dependencies: ibus_deps, link_with: td_policy,
      cpp_args: ibus_args, c_args: ibus_args,
      install: true)
    ibus_component_config = configuration_data()
    ibus_component_config.set('TD_IBUS_EXEC',
      get_option('prefix') / get_option('bindir') / 'td-ibus')
    ibus_component = configure_file(input: 'data/org.fcitx.TrongDong.IBus.xml',
      output: 'org.fcitx.TrongDong.IBus.xml',
      configuration: ibus_component_config)
    install_data(ibus_component,
      install_dir: get_option('datadir') / 'ibus' / 'component')
  endif
  trongdong = shared_module('trongdong', addon_sources,
    include_directories: td_includes,
    dependencies: [fcitx, bc_dep, unicode] + td_sys_deps + td_uinput_deps,
    cpp_args: td_addon_args,
    link_with: td_policy, gnu_symbol_visibility: 'hidden',
    link_args: ['-Wl,--exclude-libs,ALL'],
    install: true, install_dir: adir)

  install_data('data/trongdong-addon.conf', rename : 'trongdong.conf', install_dir : ddir / 'addon')
  install_data('data/trongdong.conf', install_dir : ddir / 'inputmethod')
  td_icon = 'data/fcitx-trongdong.svg'
  td_icons = get_option('datadir') / 'icons'
  td_hicolor = td_icons / 'hicolor' / 'scalable'
  install_data(td_icon, install_dir: td_hicolor / 'apps')
  if not is_android
    install_data(td_icon, install_dir: td_hicolor / 'status')
    foreach context : ['apps', 'status']
      install_data(td_icon, install_dir: td_hicolor / context,
        rename: 'org.fcitx.Fcitx5.fcitx-trongdong.svg')
    endforeach
    foreach theme : ['breeze', 'breeze-dark']
      foreach size : ['22', '24']
        install_data(td_icon, install_dir: td_icons / theme / 'status' / size)
      endforeach
    endforeach
    foreach slug : ['fcitx-trongdong-mono', 'fcitx-trongdong-v']
      foreach theme, color : {'hicolor': '#767676', 'breeze': '#232629', 'breeze-dark': '#eff0f1'}
        svg = configure_file(input: 'data/' + slug + '.svg.in',
          output: theme + '-' + slug + '.svg',
          configuration: configuration_data({'td_icon_color': color}))
        if theme == 'hicolor'
          foreach context : ['apps', 'status']
            install_data(svg, install_dir: td_hicolor / context, rename: slug + '.svg')
            install_data(svg, install_dir: td_hicolor / context,
              rename: 'org.fcitx.Fcitx5.' + slug + '.svg')
          endforeach
        else
          foreach size : ['22', '24']
            install_data(svg, install_dir: td_icons / theme / 'status' / size,
              rename: slug + '.svg')
          endforeach
        endif
      endforeach
    endforeach
  endif
  install_data(bc_dictionary, bc_dictionary_license,
    install_dir: get_option('datadir') / 'trongdong')
  install_data('LICENSE', 'licenses/BronzeCore/LICENSE-APACHE',
    install_dir: get_option('datadir') / 'trongdong' / 'licenses')
  if not is_android
    smoke = executable('addon-smoke', 'tests/addon_smoke.cpp',
      include_directories: td_includes,
      dependencies : [fcitx, unicode] + td_sys_deps, cpp_args: td_feature_args)
    test('fcitx5-addon-smoke', find_program('tests/run-smoke.sh'),
      args : [smoke, trongdong], depends : [trongdong])
    test('fcitx5-addon-logging', find_program('tests/run-smoke.sh'),
      args : [smoke, trongdong, '--check-logging'], depends : [trongdong])
    status_icon_test = executable('td-status-icon-test',
      ['tests/status_icon.cpp', 'src/fcitx/status_icon.cpp'],
      include_directories: td_includes,
      dependencies: [fcitx, bc_dep, unicode], cpp_args: td_config_args)
    test('native-status-icon-export', find_program('tests/run-smoke.sh'), args: [status_icon_test])

    test('fcitx5-addon-discovery', find_program('tests/discover.sh'),
      args : [smoke.full_path(), trongdong.full_path(),
        meson.project_source_root() / 'data/trongdong-addon.conf',
        meson.project_source_root() / 'data/trongdong.conf'],
      depends : [smoke, trongdong])

    td_policy_tests = executable('td-policy-tests', 'tests/policy.cpp',
      include_directories: td_includes,
      dependencies: [bc_dep, unicode], link_with: td_policy, cpp_args: td_feature_args)
    test('native-addon-policy', td_policy_tests)
    test('native-surrounding-cold-start', td_policy_tests, args: ['--cold-start'])
    if ebpf_enabled
      test('fcitx5-ebpf-fallback-queued-key', find_program('tests/run-smoke.sh'),
        args: [smoke, trongdong, '--check-fallback'], depends: [trongdong])
      test('fcitx5-ebpf-fallback-ambiguous', find_program('tests/run-smoke.sh'),
        args: [smoke, trongdong, '--check-ambiguous'], depends: [trongdong])
      test('fcitx5-ebpf-fallback-busy-queue', find_program('tests/run-smoke.sh'),
        args: [smoke, trongdong, '--check-fallback-busy'], depends: [trongdong])
      test('fcitx5-ebpf-shift-passthrough', find_program('tests/run-smoke.sh'),
        args: [smoke, trongdong, '--check-shift-passthrough'], depends: [trongdong])
      config_ui_test = executable('td-config-ui-test',
        ['tests/config_ui.cpp', 'src/config/settings.cpp', 'src/config/app_profiles.cpp',
         'src/config/custom_keymap.cpp',
         'src/config/lexicon_editor.cpp', 'src/ui/language.cpp', 'src/fcitx/log.cpp'],
        include_directories: td_includes,
        dependencies: [fcitx, bc_dep, unicode], link_with: td_policy, cpp_args: td_config_args)
      test('native-config-ui', find_program('tests/run-smoke.sh'), args: [config_ui_test])
      session_name_test = executable('td-session-name-test', 'tests/session_name.c',
        include_directories: td_includes,
        c_args: ['-D_POSIX_C_SOURCE=200809L', '-UNDEBUG'])
      test('native-session-socket-name', session_name_test)
      ipc_test = executable('td-ipc-tests', ['tests/ipc.cpp', 'src/ebpf/client.cpp'],
        include_directories: td_includes,
        dependencies: td_sys_deps,
        cpp_args: ['-DTD_EBPF_DAEMON_PATH="/dev/null"', '-UNDEBUG'])
      test('native-addon-daemon-ipc', ipc_test)
      test('native-addon-daemon-ipc-timeout', ipc_test, args: ['timeout'])
      test('native-addon-daemon-ipc-stuck-exit', ipc_test, args: ['stuck-exit'])
      test('native-addon-daemon-ipc-policy', ipc_test, args: ['policy'])
      ipc_guard_test = executable('td-daemon-ipc-guards', 'tests/daemon-ipc-guards.cpp',
        include_directories: include_directories('src/daemon'),
        cpp_args: ['-UNDEBUG'])
      test('native-daemon-ipc-guards', ipc_guard_test)
      test('native-daemon-launcher-guard', ipc_guard_test, args: ['--launcher'])
    endif
  endif
  if ebpf_enabled
      cpu = host_machine.cpu_family()
      if cpu == 'x86_64'
        bpf_arch = 'x86'
      elif cpu == 'aarch64'
        bpf_arch = 'arm64'
      elif cpu == 'riscv64'
        bpf_arch = 'riscv'
      else
        error('eBPF observer supports x86_64, aarch64 and riscv64')
      endif
      observer_name = 'trongdong-observer.bpf.o'
      observer_dir = get_option('libdir') / 'trongdong'
      bpf_object = custom_target(observer_name,
        input: 'src/daemon/wire-observer.bpf.c',
        output: observer_name,
        command: [bpf_clang, '-target', 'bpf', '-O2', '-g',
          '-D__TARGET_ARCH_' + bpf_arch,
          '-ffile-prefix-map=' + meson.project_source_root() + '=.',
          '-ffile-prefix-map=' + meson.project_build_root() + '=.',
          '-I' + meson.project_source_root() / 'src/ebpf',
          '-I' + meson.project_source_root() / 'src/daemon',
          '-c', '@INPUT@', '-o', '@OUTPUT@'],
        depend_files: files('src/daemon/wire-observer.h'),
        install: true, install_dir: observer_dir)
      object_path = join_paths(get_option('prefix'), observer_dir, observer_name)
      configure_file(input: 'src/daemon/object-path.h.in', output: 'object-path.h',
        configuration: {'TD_EBPF_OBJECT_PATH': object_path})
      daemon_sources = files(
        'src/daemon/daemon.cpp',
        'src/daemon/wayland-keymap-monitor.cpp',
        'src/daemon/fd-acquire.cpp',
        'src/daemon/fd-source.cpp',
        'src/daemon/fd-source-ipc.cpp',
        'src/daemon/keyboard.cpp',
        'src/daemon/keymap.cpp',
        'src/daemon/sockmap-transport.cpp',
        'src/daemon/wayland-observer.cpp',
        'src/daemon/x11-keymap.cpp',
        'src/daemon/x11.cpp',
        'src/ebpf/keymap-c.c',
        'src/fcitx/log.cpp',
      )
      fcitx5_executable = get_option('fcitx5_executable')
      if not fcitx5_executable.startswith('/') or fcitx5_executable.contains('"') or fcitx5_executable.contains('\\')
        error('fcitx5_executable must be an absolute path without quotes or backslashes')
      endif
      daemon = executable('trongdongd', daemon_sources,
        cpp_args: ['-DTD_FCITX5_EXECUTABLE="' + fcitx5_executable + '"'] + wayland_keymap_args + ['-DTD_DAEMON_LOG=1'],
        include_directories: include_directories('.', 'src', 'src/ebpf', 'src/daemon'),
        dependencies: [fcitx, bc_dep, libbpf, xcb, xcb_xinput, xcb_xtest, auto_keymap_dep] + td_sys_deps + wayland_keymap_deps,
        install: true, install_dir: get_option('bindir'))
      fd_acquire_test = executable('td-fd-acquire-test', ['tests/fd-acquire.cpp', 'src/daemon/fd-acquire.cpp', 'src/fcitx/log.cpp'],
        include_directories: include_directories('src', 'src/ebpf', 'src/daemon'),
        dependencies: [fcitx] + td_sys_deps,
        cpp_args: ['-UNDEBUG'])
      test('native-fd-acquire-guard', fd_acquire_test)
      x11_frames_test = executable('td-x11-frames-test', 'tests/x11-frames.cpp',
        include_directories: include_directories('src/daemon'), cpp_args: ['-UNDEBUG'])
      test('native-x11-frame-boundaries', x11_frames_test)
      socket_owner_cache_test = executable('td-socket-owner-cache-test', 'tests/socket-owner-cache.cpp',
        include_directories: include_directories('src/daemon'), cpp_args: ['-UNDEBUG'])
      test('native-socket-owner-cache', socket_owner_cache_test)
      socket_owner_query_test = executable('td-socket-owner-query-test', 'tests/socket-owner-query.cpp',
        include_directories: include_directories('src/daemon'), cpp_args: ['-UNDEBUG'])
      test('native-socket-owner-query', socket_owner_query_test)
      wire_noise_test = executable('td-wire-noise-test', 'tests/wire-noise.cpp',
        include_directories: include_directories('src/daemon'), cpp_args: ['-UNDEBUG'])
      test('native-observer-noise-filter', wire_noise_test)
      client_payload_test = executable('td-client-payload-test', 'tests/client-payload.cpp',
        include_directories: include_directories('src/daemon'), cpp_args: ['-UNDEBUG'])
      test('native-observer-client-payload', client_payload_test)
      observer_refresh_test = executable('td-observer-refresh-test', 'tests/observer-refresh.cpp',
        include_directories: include_directories('src/daemon'))
      test('native-observer-refresh', observer_refresh_test)
      unix_diag_test = executable('td-unix-diag-test', 'tests/unix-diag.cpp',
        include_directories: include_directories('src/daemon'), cpp_args: ['-UNDEBUG'])
      test('native-unix-diag-dump', unix_diag_test)
      test('native-unix-diag-lookup', unix_diag_test, args: ['--lookup'])
      runtime_privileges_test = executable('td-runtime-privileges-test',
        ['tests/runtime-privileges.cpp', 'src/daemon/keymap.cpp'],
        include_directories: include_directories('src', 'src/ebpf', 'src/daemon'),
        dependencies: [bc_dep] + td_sys_deps, cpp_args: ['-UNDEBUG'])
      test('native-daemon-runtime-privileges', runtime_privileges_test)
      test('native-daemon-runtime-seccomp', runtime_privileges_test, args: ['--seccomp'])

  elif ebpf_opt.enabled()
    error('eBPF build requires Linux, libbpf, xcb, xcb-xinput, xcb-xtest and clang')
  endif
else
  if not is_android
    bc = subproject('bronzecore', default_options: ['default_library=static', 'b_staticpic=true'])
    bc_dep = bc.get_variable('bronzecore_dep')
    unicode = get_option('bundled_utf8proc') ? subproject('utf8proc').get_variable('utf8proc_dep') : dependency('libutf8proc')
    td_includes = [include_directories('src', 'src/policy')]
    policy_sources = files(
      'src/policy/backspace.cpp', 'src/policy/canonical.cpp', 'src/policy/codec.cpp',
      'src/policy/completion.cpp', 'src/policy/cold_start.cpp', 'src/policy/configure.cpp',
      'src/policy/dictionary.cpp', 'src/policy/echo.cpp', 'src/policy/keymap.cpp',
      'src/policy/lexicon.cpp', 'src/policy/plan.cpp', 'src/policy/profiles.cpp',
      'src/policy/reopen.cpp', 'src/policy/runtime.cpp', 'src/policy/segment.cpp',
      'src/policy/snapshot.cpp', 'src/policy/state.cpp', 'src/policy/step.cpp',
      'src/policy/word.cpp', 'src/policy/word_file.cpp', 'src/policy/runtime_c.cpp')
    td_policy = static_library('td-policy', policy_sources,
      include_directories: td_includes, dependencies: [bc_dep, unicode],
      cpp_args: ['-DTD_WITH_EBPF=0', '-DTD_WITH_UINPUT=0'], pic: true)
    ibus_dep = dependency('ibus-1.0', required: get_option('ibus'))
    if ibus_dep.found()
      executable('td-ibus', ['src/ibus/engine.c', 'src/ibus/main.c',
                             'src/frontend/delivery_bridge.cpp'],
        include_directories: td_includes, dependencies: [ibus_dep, bc_dep, unicode],
        link_with: td_policy, cpp_args: ['-DTD_WITH_EBPF=0', '-DTD_WITH_UINPUT=0'], install: true)
      ibus_component_config = configuration_data()
      ibus_component_config.set('TD_IBUS_EXEC',
        get_option('prefix') / get_option('bindir') / 'td-ibus')
      ibus_component = configure_file(input: 'data/org.fcitx.TrongDong.IBus.xml',
        output: 'org.fcitx.TrongDong.IBus.xml', configuration: ibus_component_config)
      install_data(ibus_component,
        install_dir: get_option('datadir') / 'ibus' / 'component')
    endif
  endif
endif
