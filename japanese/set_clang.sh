# Set up a clang build with the EUC-JP internal code (see
# sys/unix/hints/clang-euc). Counterpart of set_lnx.sh/set_mac.sh.
# Requires nkf. Run from the base directory:
#   sh japanese/set_clang.sh && make all

# Convert the whole tree (sources and dat) to EUC-JP, like set_lnx.sh.
find . -type f | xargs -n20 nkf -e --overwrite

# The yacc/lex shipped with the macOS Command Line Tools are Xcode-only
# stubs. Use the pregenerated parsers from sys/share instead; copying
# them gives fresh mtimes so make will not try to regenerate them.
cp sys/share/lev_yacc.c sys/share/lev_lex.c \
   sys/share/dgn_yacc.c sys/share/dgn_lex.c util/
cp sys/share/lev_comp.h sys/share/dgn_comp.h include/

sh sys/unix/setup.sh sys/unix/hints/clang-euc
