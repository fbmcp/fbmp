# Author: Ioannis Brant-Ioannidis

# Compiled into fbmp with -DFBMP_EXTRA_PARSERS=parsers/contrib/example_kv
fbmp_add_parser(
  NAME     example_kv
  FACTORY  contrib::CreateExampleKvParser
  HEADER   example_kv.h
  SOURCES  example_kv.cc)
