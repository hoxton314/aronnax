
foreach man : ['', '-desktop', '-connect-server']
  install_data('nemo' + man + '.1',
    install_dir: get_option('mandir') / 'man1',
    rename: app_name + man + '.1',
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
