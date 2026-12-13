# The processing, without a user interface: the plug-in and the tests link it. The interface's
# analyzer is AudioBox EQ's (pffft)
delay_dsp = static_library(
    'delay-dsp',
    'Delay.cpp',
    cpp_args : ['-O3', '-ffp-contract=fast'],
    pic : true,
    gnu_symbol_visibility : 'hidden')

delay_dsp_dep = declare_dependency(link_with : delay_dsp)

test('delay', executable('delay-test', 'Test.cpp', dependencies : [delay_dsp_dep, cz_audiobox_dep]), timeout : 300)

shared_module(
    'audiobox-delay',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    include_directories : eq_inc,
    link_with : pffft_lib,
    dependencies : example_deps + [delay_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
