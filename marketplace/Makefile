# The catalog of the self-modifying OS for Cozystack. See README.md.
.PHONY: check gen

check:   ## the catalog's checks, mistakes included; needs helm and cozypkg
	python3 tools/check.py

gen:     ## catalog entries from the charts
	python3 tools/gen-appdefs.py repos/selfos/packages/system/selfos-rd
