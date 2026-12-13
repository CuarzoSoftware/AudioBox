# The processing and the sample library, without a user interface: the plug-in and the tests link
# it. FLAC decoding: dr_flac (third_party/dr_libs); downloads: the system's libcurl, loaded at run time
piano_dsp = static_library(
    'piano-dsp',
    'Library.cpp',
    'Piano.cpp',
    include_directories : include_directories('../../third_party/dr_libs', is_system : true),
    cpp_args : ['-O3', '-ffp-contract=fast'],
    dependencies : [dependency('threads'), meson.get_compiler('cpp').find_library('dl', required : false)],
    pic : true,
    gnu_symbol_visibility : 'hidden')

piano_dsp_dep = declare_dependency(link_with : piano_dsp, dependencies : dependency('threads'))

piano_test = executable('piano-test', 'Test.cpp', dependencies : [piano_dsp_dep, cz_audiobox_dep])
test('piano', piano_test, timeout : 300)

shared_module(
    'audiobox-piano',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    dependencies : example_deps + [piano_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
