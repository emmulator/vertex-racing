# vertex-racing: Vertex Racing.  The targets people ask for, from the top.
#
#   make release                     the shareable package (no ROM in it)
#   make bundle ROM=... [CARD=...]   a whole card folder for your own use
#   make vracer ROM=...              the main build only
#   make host                        the PC programs of the engine
#
# See uvmc2/vracer/Makefile and AGENTS.md.
.PHONY: release bundle vracer host

release bundle vracer:
	$(MAKE) -C uvmc2/vracer $@

host:
	$(MAKE) -C engine host
