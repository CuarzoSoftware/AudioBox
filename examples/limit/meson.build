# The processing, without a user interface: the plug-in and the tests link it. Its oversampling is
# AudioBox EQ's (eq_dsp)
limit_dsp = static_library(
    'limit-dsp',
    'Limiter.cpp',
    include_directories : [eq_inc, hiir_inc],
    cpp_args : ['-O3', '-ffp-contract=fast'],
    dependencies : eq_dsp_dep,
    pic : true,
    gnu_symbol_visibility : 'hidden')

limit_dsp_dep = declare_dependency(link_with : limit_dsp, dependencies : eq_dsp_dep)

test('limit', executable('limit-test', 'Test.cpp', dependencies : [limit_dsp_dep, cz_audiobox_dep]), timeout : 300)

shared_module(
    'audiobox-limit',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    include_directories : [eq_inc, hiir_inc],
    dependencies : example_deps + [limit_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
