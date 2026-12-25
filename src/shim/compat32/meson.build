# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
#
# SPDX-License-Identifier: GPL-3.0-or-later
shim32_arch = ['-m32']
shim32 = shared_module('trongdong-shim',
  files('../shim.c', '../activation.c', '../keymap-cache.c'),
  include_directories: include_directories('../..', '../../ebpf'),
  override_options: ['c_std=c11'],
  c_args: shim32_arch + ['-D_GNU_SOURCE'],
  link_args: shim32_arch + ['-ldl', '-Wl,-Bsymbolic-functions',
    '-Wl,--version-script=' + meson.project_source_root() / 'src/shim/shim.map'],
  link_depends: files('../shim.map'),
  gnu_symbol_visibility: 'hidden',
  install: true,
  install_dir: 'lib32')

test('shim32-exports', find_program('../test-shim.sh'),
  args: [find_program('nm').full_path(), shim32],
  depends: shim32)
