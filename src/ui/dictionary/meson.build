# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
#
# SPDX-License-Identifier: GPL-3.0-or-later
qt6 = import('qt6')
dictionary_moc = qt6.compile_moc(
  headers: 'plugin.hpp',
  dependencies: [dict_qt, dict_widgets],
  include_directories: include_directories('.'))
shared_module('trongdong-dictionary', 'plugin.cpp', 'editor.cpp', 'edit_words.cpp', 'word_transfer.cpp', 'word_text.cpp', 'store.cpp', dictionary_moc,
  dependencies: [dict_qt, dict_widgets],
  install: true, install_dir: adir / 'qt6')

test('dictionary-word-text', executable('td-dictionary-word-text-test',
  '../../../tests/dictionary_word_text.cpp', 'word_text.cpp',
  include_directories: include_directories('.'), dependencies: dict_qt))
