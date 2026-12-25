# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
#
# SPDX-License-Identifier: GPL-3.0-or-later
project('utf8proc', 'c')
inc = include_directories('.')
lib = static_library('td-utf8proc', 'utf8proc.c',
  c_args: ['-DUTF8PROC_STATIC'], include_directories: inc, pic: true)
utf8proc_dep = declare_dependency(link_with: lib, include_directories: inc,
  compile_args: ['-DUTF8PROC_STATIC'])
install_data('LICENSE.md', rename: 'utf8proc-LICENSE.md',
  install_dir: get_option('datadir') / 'trongdong' / 'licenses')
