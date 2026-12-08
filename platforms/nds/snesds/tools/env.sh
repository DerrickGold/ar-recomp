# snes-ds toolchain environment: . snesds/tools/env.sh (or source a game's env that does).
# BlocksDS via Wonderful in /opt/wonderful (uninstall: sudo rm -rf /opt/wonderful). Shell profiles are untouched.
export WONDERFUL_TOOLCHAIN=/opt/wonderful
export BLOCKSDS=/opt/wonderful/thirdparty/blocksds/core
export BLOCKSDSEXT=/opt/wonderful/thirdparty/blocksds/external
export PATH=/opt/wonderful/bin:/opt/wonderful/toolchain/gcc-arm-none-eabi/bin:$PATH
export MELONDS_BIGRAM=${MELONDS_BIGRAM:-$HOME/Documents/Programming/melonDS-bigram/build-core/melonds-bigram}
# Set by the game's env (or by snes-ds's own scripts) before sourcing this:
#   SNESDS_ROOT     the snesds/ folder
#   SNESDS_RUNTIME  the snesrecomp-go runtime the game builds against (its runtime/ folder;
#                   needed by the build scripts)
: "${SNESDS_ROOT:?set SNESDS_ROOT to the snesds/ folder}"
export SNESDS_ROOT SNESDS_RUNTIME
# A game opts in before sourcing this file. Both processors must use the same mode.
export SNESDS_SPC_BATCHING=${SNESDS_SPC_BATCHING:-off}
case "$SNESDS_SPC_BATCHING" in
    off) SNESDS_SPC_DEFS= ;;
    polls) SNESDS_SPC_DEFS="-DSNESRECOMP_REMOTE_APU_POLLS=1 -DARDS_BATCH_APU_POLLS=1" ;;
    packets) SNESDS_SPC_DEFS="-DSNESRECOMP_REMOTE_APU_POLLS=1 -DARDS_BATCH_APU_POLLS=1 -DARDS_CHUNK_APU_TRANSFERS=1" ;;
    *) echo "SNESDS_SPC_BATCHING must be off, polls, or packets" >&2; return 2 ;;
esac

# The runtime config every snes-ds game builds its core and port with (docs/PORTING.md 2.0).
export SNESDS_RUNTIME_DEFS="-DSNESRECOMP_TRACE=0 -DSNESRECOMP_REVERSE_DEBUG=0 -DSYSTEM_VOLUME_MIXER_AVAILABLE=0 -include snesds_runtime_config.h -DSNESRECOMP_PLATFORM_HOOKS=1 $SNESDS_SPC_DEFS"
