# The processing, without a user interface: the plug-in and the tests link it. Its side chain EQ and
# its oversampling are AudioBox EQ's (eq_dsp)
comp_dsp = static_library(
    'comp-dsp',
    'Compressor.cpp',
    include_directories : [eq_inc, hiir_inc],
    cpp_args : ['-O3', '-ffp-contract=fast'],
    dependencies : eq_dsp_dep,
    pic : true,
    gnu_symbol_visibility : 'hidden')

comp_dsp_dep = declare_dependency(link_with : comp_dsp, dependencies : eq_dsp_dep)

test('comp', executable('comp-test', 'Test.cpp', dependencies : [comp_dsp_dep, cz_audiobox_dep]), timeout : 300)

shared_module(
    'audiobox-comp',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    include_directories : [eq_inc, hiir_inc],
    dependencies : example_deps + [comp_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
