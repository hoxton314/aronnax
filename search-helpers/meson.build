libgsf = dependency('libgsf-1', required: true)

# The helper programs are identical to Nemo's; install them in a private
# libexec dir (instead of bindir) so both packages can be installed, and point
# the .nemo_search_helper files at them by absolute path.
helperExecDir = join_paths(libExecPath, app_name)

mso_to_txt_sources = [
  'nemo-mso-to-txt.c'
]

mso_to_txt = executable('nemo-mso-to-txt',
  mso_to_txt_sources,
  dependencies: [libgsf, gio, glib],
  install: true,
  install_dir: helperExecDir,
)

ppt_to_txt_sources = [
  'nemo-ppt-to-txt.c'
]

ppt_to_txt = executable('nemo-ppt-to-txt',
  ppt_to_txt_sources,
  dependencies: [gio, glib],
  install: true,
  install_dir: helperExecDir,
)

install_data(
    ['nemo-xls-to-txt', 'nemo-odf-to-txt'],
    install_dir: helperExecDir,
    install_mode: 'rwxr-xr-x'
)

foreach helper : ['epub2text', 'mso', 'mso-ppt', 'mso-xls', 'odf']
  custom_target(helper + '-search-helper',
    input: helper + '.nemo_search_helper',
    output: helper + '.nemo_search_helper',
    command: [find_program('sed'), '-E', '-e',
      '/^(Try)?Exec=/s|nemo-|@0@/nemo-|g'.format(helperExecDir), '@INPUT@'],
    capture: true,
    install: true,
    install_dir: join_paths(nemoDataPath, 'search-helpers'),
  )
endforeach

install_data(
    'nemo-epub2text',
    install_dir: helperExecDir,
    install_mode: 'rwxr-xr-x'
)

subdir('third-party')