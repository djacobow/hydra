project('hydra', 'c',
  version: '0.1.0',
  default_options: ['warning_level=3'])

sources = files(
  'src/hydra.c',
  'src/hex_formatters.c',
)

glib_dep = dependency('glib-2.0')
gio_dep = dependency('gio-2.0')
gobject_dep = dependency('gobject-2.0')

# Include directories
inc_dirs = include_directories(
  'src'
)

c_args = [ '-Wall' ]

# Executable
executable('hydra',
  sources,
  dependencies: [glib_dep, gio_dep, gobject_dep],
  include_directories: inc_dirs,
  c_args: c_args,
  install: false,
)
