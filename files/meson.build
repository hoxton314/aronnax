message('Copying ./files structure')

install_subdir('usr/share/nemo',
  install_dir: nemoDataPath,
  strip_directory: true,
  exclude_files: [ 'action-info.md', 'script-info.md', 'actions/sample.nemo_action' ],
)

foreach doc : [ [ 'action-info.md', '' ], [ 'script-info.md', '' ], [ 'sample.nemo_action', 'actions' ] ]
  custom_target(doc[0],
    input: 'usr/share/nemo' / doc[1] / doc[0],
    output: doc[0],
    command: [ sed, '-E', '-f', aronnax_names, '@INPUT@' ],
    capture: true,
    depend_files: aronnax_names,
    install: true,
    install_dir: nemoDataPath / doc[1],
  )
endforeach
