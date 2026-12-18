# The processing and the sample library, without a user interface: the plug-in and the tests link
# it. FLAC decoding: dr_flac (third_party/dr_libs); downloads: the system's libcurl, loaded at run time
sampled_piano_dsp = static_library(
    'sampled-piano-dsp',
    'Library.cpp',
    'Piano.cpp',
    include_directories : include_directories('../../third_party/dr_libs', is_system : true),
    cpp_args : ['-O3', '-ffp-contract=fast'],
    dependencies : [dependency('threads'), meson.get_compiler('cpp').find_library('dl', required : false)],
    pic : true,
    gnu_symbol_visibility : 'hidden')

sampled_piano_dsp_dep = declare_dependency(link_with : sampled_piano_dsp, dependencies : dependency('threads'))

sampled_piano_test = executable('sampled-piano-test', 'Test.cpp', dependencies : [sampled_piano_dsp_dep, cz_audiobox_dep])
test('sampled-piano', sampled_piano_test, timeout : 300)

shared_module(
    'audiobox-sampled-piano',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    dependencies : example_deps + [sampled_piano_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
