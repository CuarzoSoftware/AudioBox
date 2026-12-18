# Installed, or built with it in the Cuarzo tree (subprojects/cz-audiobox)
cz_core_dep = dependency('cz-core', fallback : ['cz-core', 'cz_core_dep'])
cz_skia_dep = dependency('cz-skia', fallback : ['cz-skia', 'cz_skia_dep'], include_type : 'system')
cz_ream_dep = dependency('cz-ream', fallback : ['cz-ream', 'cz_ream_dep'])
cz_kay_dep  = dependency('cz-kay', fallback : ['cz-kay', 'cz_kay_dep'])
example_deps = [cz_audiobox_dep, cz_kay_dep, cz_core_dep, cz_ream_dep, cz_skia_dep]

# Plug-ins go where hosts look for them: <libdir>/clap (or ~/.clap, for a user's own). Multiarch
# libdirs (Debian's lib/aarch64-linux-gnu, ...) aren't searched by hosts: lib/clap there, the CLAP
# spec's Linux location
clap_dir = get_option('libdir') / 'clap'

if get_option('libdir').contains('-linux-')
    clap_dir = 'lib' / 'clap'
endif

# What the examples' user interfaces share (common/Ui.h), their plug-ins (common/Plugin.h) and their CLAP plumbing (common/Clap.h)
common_inc = include_directories('common')
common_ui = static_library(
    'audiobox-ui',
    'common/Ui.cpp',
    dependencies : example_deps,
    pic : true,
    gnu_symbol_visibility : 'hidden')
common_ui_dep = declare_dependency(link_with : common_ui, include_directories : common_inc)

subdir('gain')
subdir('eq')
subdir('comp')
subdir('sat')
subdir('verb')
subdir('limit')
subdir('delay')
subdir('sampled-piano')
subdir('drums')
subdir('synth')
subdir('piano')
