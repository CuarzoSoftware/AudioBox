# Installed, or built with it in the Cuarzo tree (subprojects/cz-audiobox)
cz_core_dep = dependency('cz-core', fallback : ['cz-core', 'cz_core_dep'])
cz_skia_dep = dependency('cz-skia', fallback : ['cz-skia', 'cz_skia_dep'], include_type : 'system')
cz_ream_dep = dependency('cz-ream', fallback : ['cz-ream', 'cz_ream_dep'])
cz_kay_dep  = dependency('cz-kay', fallback : ['cz-kay', 'cz_kay_dep'])
example_deps = [cz_audiobox_dep, cz_kay_dep, cz_core_dep, cz_ream_dep, cz_skia_dep]

# Plug-ins go where hosts look for them: <libdir>/clap (or ~/.clap, for a user's own)
clap_dir = get_option('libdir') / 'clap'

subdir('gain')
subdir('eq')
