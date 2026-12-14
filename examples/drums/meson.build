# The processing and the kit, without a user interface: the plug-in and the tests link it. FLAC
# decoding: dr_flac (third_party/dr_libs); downloads: the system's libcurl, loaded at run time
drums_dsp = static_library(
    'drums-dsp',
    'Kit.cpp',
    'Drums.cpp',
    include_directories : include_directories('../../third_party/dr_libs', is_system : true),
    cpp_args : ['-O3', '-ffp-contract=fast'],
    dependencies : [dependency('threads'), meson.get_compiler('cpp').find_library('dl', required : false)],
    pic : true,
    gnu_symbol_visibility : 'hidden')

drums_dsp_dep = declare_dependency(link_with : drums_dsp, dependencies : dependency('threads'))

drums_test = executable('drums-test', 'Test.cpp', dependencies : [drums_dsp_dep, cz_audiobox_dep])
test('drums', drums_test, timeout : 300)

# Two plug-ins in one file: AudioBox Drums (stereo) and AudioBox Drums (Multi-Output)
shared_module(
    'audiobox-drums',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    dependencies : example_deps + [drums_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
