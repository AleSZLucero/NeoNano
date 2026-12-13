AM_CPPFLAGS = -include $(top_builddir)/config.h \
              -DLOCALEDIR=\"$(localedir)\" -DSYSCONFDIR=\"$(sysconfdir)\" \
              -I$(top_builddir)/lib -I$(top_srcdir)/lib \
              -I$(top_srcdir)/include -I$(builddir)

CLEANFILES = revision.h

if BUILDING_FROM_GIT
SOMETHING = "REVISION \"`git describe --tags 2>/dev/null`\""
else
SOMETHING = "PLAINBUILD \"from tarball\""
endif

nano/nano.o: revision.h
nano/winio.o: revision.h

revision.h: FORCE
	@[ -f $@ ] || touch $@
	@! git describe >/dev/null 2>&1 || \
		echo "#define $(SOMETHING)" | cmp -s $@ - || \
		echo "#define $(SOMETHING)" > $@
FORCE:

# Módulos aislados: SOLO ven include/neonano/ y src/modules/
noinst_LIBRARIES = libneonano_modules.a
libneonano_modules_a_CPPFLAGS = -include $(top_builddir)/config.h \
                                -I$(top_srcdir)/include \
                                -I$(srcdir)/modules
libneonano_modules_a_SOURCES = \
                modules/neonano.c \
                modules/neonano.h \
                modules/json/cJSON.c \
                modules/json/cJSON.h \
                modules/lsp/lsp.c \
                modules/lsp/lsp.h

bin_PROGRAMS = neonano
neonano_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/nano
neonano_SOURCES = \
                nano/definitions.h \
                nano/prototypes.h \
                nano/browser.c \
                nano/chars.c \
                nano/color.c \
                nano/cut.c \
                nano/files.c \
                nano/global.c \
                nano/help.c \
                nano/history.c \
                nano/move.c \
                nano/nano.c \
                nano/prompt.c \
                nano/rcfile.c \
                nano/search.c \
                nano/text.c \
                nano/utils.c \
                nano/winio.c \
                bridge/bridge.c

neonano_LDADD = libneonano_modules.a $(top_builddir)/lib/libgnu.a @LIBINTL@ \
                $(GETRANDOM_LIB) $(CLOCK_TIME_LIB) $(LIBTHREAD)
