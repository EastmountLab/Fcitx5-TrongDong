# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
#
# SPDX-License-Identifier: GPL-3.0-or-later
# Fcitx5 Android host ABI from the Prefab SDK.
prefab_root = meson.get_external_property('fcitx_android_prefab')
android_abi = meson.get_external_property('android_abi')
fcitx_args = []
fcitx_libs = []
foreach part : ['Core', 'Config', 'Utils']
  module = 'Fcitx5' + part
  module_dir = prefab_root / 'modules' / module
  fcitx_args += ['-isystem', module_dir / 'include']
  fcitx_libs += meson.get_compiler('cpp').find_library(module,
    dirs: [module_dir / 'libs' / ('android.' + android_abi)], static: false)
endforeach
fcitx = declare_dependency(compile_args: fcitx_args, dependencies: fcitx_libs)
