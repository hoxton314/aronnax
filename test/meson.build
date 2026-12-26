
test('Search Engine test',
  executable('test-nemo-search-engine',
    [ 'test-nemo-search-engine.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
  ),
  args: []
)

test('Directory Async test',
  executable('test-nemo-directory-async',
    [ 'test-nemo-directory-async.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
  ),
  args: []
)

test('Copy test',
  executable('test-nemo-copy',
    [ 'test-copy.c', 'test.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
    c_args: nemo_definitions,
  ),
  args: []
)

test('Content Search test',
  executable('test-nemo-search-content',
    [ 'test-nemo-search-content.c' ],
    include_directories: [ rootInclude, ],
    dependencies: [ gtk, nemo_private ],
  ),
  args: []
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
