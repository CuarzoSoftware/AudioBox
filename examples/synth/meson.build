# The processing (engines, effects, presets), without a user interface: the plug-in and the tests
# link it. FFT: PFFFT and oversampling: HIIR, as built for the EQ (../eq)
synth_dsp = static_library(
    'synth-dsp',
    'Effects.cpp',
    'Engine.cpp',
    'Oscillators.cpp',
    'Params.cpp',
    'Physical.cpp',
    'Presets.cpp',
    'Wavetables.cpp',
    include_directories : [eq_inc, hiir_inc],
    cpp_args : ['-O3', '-ffp-contract=fast'],
    link_with : pffft_lib,
    dependencies : [dependency('threads'), clap_dep],
    pic : true,
    gnu_symbol_visibility : 'hidden')

synth_dsp_dep = declare_dependency(link_with : [synth_dsp, pffft_lib], dependencies : dependency('threads'))

test('synth', executable('synth-test', 'Test.cpp', dependencies : [synth_dsp_dep, cz_audiobox_dep]), timeout : 600)

shared_module(
    'audiobox-synth',
    'Plugin.cpp',
    'View.cpp',
    name_prefix : '',
    name_suffix : 'clap',
    dependencies : example_deps + [synth_dsp_dep, common_ui_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : clap_dir)
