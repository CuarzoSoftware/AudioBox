add_languages('c', native : false, required : true)

# PFFFT (FFT) and HIIR (oversampling), vendored: see third_party
pffft_dir = meson.project_source_root() / 'third_party/pffft'
pffft_lib = static_library(
    'eq-pffft',
    pffft_dir / 'src/pffft.c',
    pffft_dir / 'src/pffft_double.c',
    pffft_dir / 'src/pffft_common.c',
    include_directories : include_directories('../../third_party/pffft/include/pffft', '../../third_party/pffft/include', '../../third_party/pffft/src'),
    c_args : ['-O3'],
    override_options : ['warning_level=0', 'c_std=c11'],
    pic : true,
    gnu_symbol_visibility : 'hidden')

eq_inc = include_directories('.', '../../third_party/pffft/include', is_system : false)
hiir_inc = include_directories('../../third_party/hiir', is_system : true)

# The processing, without a user interface: the plug-in and the tests link it
eq_dsp = static_library(
    'eq-dsp',
    'Design.cpp',
    'Engine.cpp',
    include_directories : [eq_inc, hiir_inc],
    cpp_args : ['-O3', '-ffp-contract=fast'],
    link_with : pffft_lib,
    dependencies : dependency('threads'),
    pic : true,
    gnu_symbol_visibility : 'hidden')

eq_dsp_dep = declare_dependency(link_with : [eq_dsp, pffft_lib], include_directories : eq_inc, dependencies : dependency('threads'))

shared_module(
    'audiobox-eq',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    dependencies : example_deps + [eq_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)

test('eq', executable('eq-test', 'Test.cpp', dependencies : [eq_dsp_dep, cz_audiobox_dep]), timeout : 300)
