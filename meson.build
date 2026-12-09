project('gimpilbm', 'c',
  version: '1.0.4',
  license: 'GPL-2.0-only',
  meson_version: '>=0.60.0',
  default_options: [
    'c_std=c11',
    'warning_level=2',
    'buildtype=debugoptimized',
  ],
)

cc = meson.get_compiler('c')
add_project_arguments(cc.get_supported_arguments([
    '-Wno-unused-parameter',
    '-Wmissing-prototypes',
    '-Wstrict-prototypes',
    '-Wshadow',
    '-Wvla',
    '-Wformat=2',
  ]),
  language: 'c',
)

if get_option('fuzzing')
  # Coverage instrumentation for the codec library; the fuzz target links
  # libFuzzer itself below.
  add_project_arguments('-fsanitize=fuzzer-no-link', language: 'c')
endif

# The codec has no dependencies, so its tests run without GIMP installed.
codec = static_library('ilbmcodec',
  'src/ilbm-common.c',
  'src/ilbm-read.c',
  'src/ilbm-write.c',
  'src/ilbm-ham.c',
  pic: true,
)
codec_dep = declare_dependency(
  link_with: codec,
  include_directories: include_directories('src'),
)

gimp_dep = dependency('gimp-3.0', version: '>=3.0.0', required: get_option('plugin'))
gimpui_dep = dependency('gimpui-3.0', version: '>=3.0.0', required: get_option('plugin'))

if gimp_dep.found() and gimpui_dep.found()
  plugin_c_args = ['-DPLUGIN_VERSION="@0@"'.format(meson.project_version())]
  plugin_link_args = []
  plugin_rpath = ''

  if host_machine.system() == 'darwin'
    # Match the deployment target and library location of the official GIMP.app.
    macos_min = '-mmacos-version-min=' + get_option('macos-min-version')
    plugin_c_args += [macos_min, '-Werror=unguarded-availability-new']
    plugin_link_args += [macos_min, '-Wl,-headerpad_max_install_names']
    plugin_rpath = get_option('macos-gimp-app') / 'Contents/lib'
  endif

  plugindir = get_option('plugindir')
  if plugindir == ''
    plugindir = gimp_dep.get_variable(pkgconfig: 'gimplibdir') / 'plug-ins'
  endif

  # GIMP 3 only loads a plug-in from a folder with the same name.
  executable('file-ilbm',
    'src/file-ilbm.c',
    dependencies: [codec_dep, gimp_dep, gimpui_dep],
    c_args: plugin_c_args,
    link_args: plugin_link_args,
    build_rpath: plugin_rpath,
    install_rpath: plugin_rpath,
    win_subsystem: 'windows',
    install: true,
    install_dir: plugindir / 'file-ilbm',
  )
endif

if get_option('tests')
  foreach name : ['test-decode', 'test-encode', 'test-roundtrip']
    test(name, executable(name, 'tests' / name + '.c', dependencies: codec_dep))
  endforeach

  # Converts between ILBM and PAM; used to compare against FFmpeg's decoder.
  ilbm_tool = executable('ilbm-tool', 'tests/ilbm-tool.c', dependencies: codec_dep)
  python = find_program('python3', 'python', required: false)
  ffmpeg = find_program('ffmpeg', required: false)
  if python.found() and ffmpeg.found()
    test('ffmpeg-crosscheck', python,
      args: [files('tests/crosscheck.py'), ilbm_tool, ffmpeg],
      timeout: 120,
    )
  endif
endif

if get_option('fuzzing')
  executable('fuzz-ilbm', 'tests/fuzz-ilbm.c',
    dependencies: codec_dep,
    c_args: ['-fsanitize=fuzzer'],
    link_args: ['-fsanitize=fuzzer'],
  )
endif

# "meson dist" adds a ready-made gimp-ilbm-plugin.spec, for "rpmbuild -tb <tarball>".
meson.add_dist_script('build-aux/rpm/dist-spec.sh',
  files('build-aux/rpm/gimp-ilbm-plugin.spec.in'),
  meson.project_version(),
)
