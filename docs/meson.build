
foreach man : ['', '-desktop', '-connect-server']
  custom_target('man' + man,
    input: 'nemo' + man + '.1',
    output: app_name + man + '.1',
    command: [ sed, '-E', '-f', aronnax_names, '@INPUT@' ],
    capture: true,
    depend_files: aronnax_names,
    install: true,
    install_dir: get_option('mandir') / 'man1',
  )
endforeach

if gtkdoc_enabled
  subdir('reference')
endif

# Just for Dist
extraMans = [
  'dnd.txt',
  'key_mouse_navigation.txt',
  'load-states.dia',
  'nemo-io.txt',
  'style-guide.html',
]
