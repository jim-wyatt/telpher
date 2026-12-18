# libvterm (MIT): a VT220/xterm terminal emulator core in plain C, the
# version the Neovim project maintains, plus the "dim" attribute.
idf_component_register(SRCS src/encoding.c src/keyboard.c src/mouse.c src/parser.c src/pen.c
                            src/screen.c src/state.c src/unicode.c src/vterm.c
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src)
target_compile_options(${COMPONENT_LIB} PRIVATE -w) # third-party code: its warnings are not ours to fix
