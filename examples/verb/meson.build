# The processing, without a user interface: the plug-in and the tests link it. Its post EQ is
# AudioBox EQ's (eq_dsp)
verb_dsp = static_library(
    'verb-dsp',
    'Reverb.cpp',
    include_directories : [eq_inc, hiir_inc],
    cpp_args : ['-O3', '-ffp-contract=fast'],
    dependencies : eq_dsp_dep,
    pic : true,
    gnu_symbol_visibility : 'hidden')

verb_dsp_dep = declare_dependency(link_with : verb_dsp, dependencies : eq_dsp_dep)

test('verb', executable('verb-test', 'Test.cpp', dependencies : [verb_dsp_dep, cz_audiobox_dep]), timeout : 300)

shared_module(
    'audiobox-verb',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    include_directories : [eq_inc, hiir_inc],
    dependencies : example_deps + [verb_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
