# These run until they are stopped, or need files to work on, so they are built for running
# by hand and are not part of `meson test`.
foreach manual_test : [
  [ 'test-nemo-search-engine', [ 'test-nemo-search-engine.c' ] ],
  [ 'test-nemo-directory-async', [ 'test-nemo-directory-async.c' ] ],
  [ 'test-nemo-copy', [ 'test-copy.c', 'test.c' ] ],
]
  executable(manual_test[0],
    manual_test[1],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
    c_args: nemo_definitions,
  )
endforeach

# Don't depend on what is installed, and keep out of the user's files and settings.
test_env = environment()
test_env.set('GSETTINGS_SCHEMA_DIR', meson.project_build_root() / 'libnemo-private')
test_env.set('GSETTINGS_BACKEND', 'memory')
test_env.set('GIO_USE_VFS', 'local')
test_env.set('NO_AT_BRIDGE', '1')
foreach dir : [ 'config', 'data', 'cache' ]
  test_env.set('XDG_' + dir.to_upper() + '_HOME', meson.current_build_dir() / 'xdg' / dir)
endforeach

test('Content Search test',
  executable('test-nemo-search-content',
    [ 'test-nemo-search-content.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
  ),
  depends: test_schemas,
  env: test_env,
)

test('Action test',
  executable('test-nemo-action',
    [ 'test-nemo-action.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
    c_args: nemo_definitions,
  ),
  depends: test_schemas,
  env: test_env,
)

test('Search test',
  executable('test-nemo-search',
    [ 'test-nemo-search.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
    c_args: [ '-DSCHEMA_DIR="@0@"'.format(meson.project_source_root() / 'libnemo-private') ],
  ),
  timeout: 60,
)

helper_args = [ files('../search-helpers/nemo-odf-to-txt') ]
if get_option('search_helpers')
  helper_args += mso_to_txt
endif

test('Search helpers test',
  find_program('python3'),
  args: [ files('test-search-helpers.py') ] + helper_args,
)

test('File operations test',
  executable('test-nemo-file-operations',
    [ 'test-file-operations.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private, xapp ],
    c_args: [ nemo_definitions, '-DSCHEMA_DIR="@0@"'.format(meson.project_source_root() / 'libnemo-private') ],
  ),
  timeout: 60,
)
