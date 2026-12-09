project(
    'cz-audiobox',
    'cpp',
    version : '0.1.0',
    license : 'LGPL-2.1-only',
    meson_version : '>= 0.60.0',
    default_options : [
        'warning_level=2',
        'cpp_std=c++20',
        'buildtype=debugoptimized',
    ]
)

# CLAP's headers: the system's (clap-devel, clap-dev...), or the copy in third_party (MIT)
clap_dep = dependency('clap', version : '>= 1.2.0', required : false)

if not clap_dep.found()
    clap_dep = declare_dependency(include_directories : include_directories('third_party/clap/include', is_system : true))
endif

# The extension: a header, nothing to link
cz_audiobox_dep = declare_dependency(include_directories : include_directories('include'), dependencies : clap_dep)
meson.override_dependency('cz-audiobox', cz_audiobox_dep)
install_headers('include/audiobox/kay-ui.h', subdir : 'audiobox')

import('pkgconfig').generate(
    name : 'cz-audiobox',
    description : 'CLAP plug-in user interfaces made with Kay (a CLAP extension)',
    url : 'https://github.com/CuarzoSoftware/AudioBox')

if get_option('examples')
    subdir('examples')
endif
