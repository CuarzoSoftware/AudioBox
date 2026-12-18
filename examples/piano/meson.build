# The processing, without a user interface: the plug-in, the tests and the calibration link it. The
# room is AudioBox Verb's (verb_dsp)
piano_dsp = static_library(
    'piano-dsp',
    'Engine.cpp',
    'Model.cpp',
    'Params.cpp',
    'Soundboard.cpp',
    include_directories : [eq_inc, hiir_inc, include_directories('../verb')],
    cpp_args : ['-O3', '-ffp-contract=fast'],
    dependencies : [verb_dsp_dep, dependency('threads')],
    link_with : pffft_lib,
    pic : true,
    gnu_symbol_visibility : 'hidden')

piano_dsp_dep = declare_dependency(link_with : [piano_dsp, pffft_lib], dependencies : [verb_dsp_dep, dependency('threads')])

piano_test = executable('piano-test', 'Test.cpp', dependencies : [piano_dsp_dep, cz_audiobox_dep])
test('piano', piano_test, timeout : 600)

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
