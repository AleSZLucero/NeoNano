AM_CPPFLAGS = -include $(top_builddir)/config.h \
		-DLOCALEDIR=\"$(localedir)\" -DSYSCONFDIR=\"$(sysconfdir)\" \
		-I$(top_builddir)/lib -I$(top_srcdir)/lib

CLEANFILES = revision.h

if BUILDING_FROM_GIT
SOMETHING = "REVISION \"`git describe --tags 2>/dev/null`\""
else
SOMETHING = "PLAINBUILD \"from tarball\""
endif

nano.o: revision.h
winio.o: revision.h

revision.h: FORCE
	@[ -f $@ ] || touch $@
	@! git describe >/dev/null 2>&1 || \
		echo "#define $(SOMETHING)" | cmp -s $@ - || \
		echo "#define $(SOMETHING)" > $@
FORCE:

bin_PROGRAMS = neonano
neonano_SOURCES = \
		definitions.h \
		prototypes.h \
		browser.c \
		chars.c \
		color.c \
		cut.c \
		files.c \
		global.c \
		help.c \
		history.c \
		move.c \
		nano.c \
		prompt.c \
		rcfile.c \
		search.c \
		text.c \
		utils.c \
		winio.c \
		modules/neonano.c \
		modules/neonano.h \
		modules/lsp/cJSON.c \
		modules/lsp/cJSON.h \
		modules/lsp/lsp.c \
		modules/lsp/lsp.h

neonano_LDADD = $(top_builddir)/lib/libgnu.a @LIBINTL@ \
		$(GETRANDOM_LIB) $(CLOCK_TIME_LIB) $(LIBTHREAD)
