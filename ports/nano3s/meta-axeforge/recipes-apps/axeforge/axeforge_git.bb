SUMMARY = "AxeForge for the Avalon Nano 3S"
DESCRIPTION = "The AxeForge web UI and features (work modes, quiet hours, history, \
alerts, charts) on top of Canaan's miner. Takes the place of miner-web."
HOMEPAGE = "https://github.com/IsSasoriDev/AxeForge"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://third_party/LICENSE;md5=d3e69d3d465fba0ca6b5f837f6945322"

# AXEFORGE_SRC: a checkout of the AxeForge repository (set it in local.conf);
# the recipe builds ports/nano3s and gzips the web UI from main/web.
AXEFORGE_SRC ??= "${TOPDIR}/../axeforge"
inherit externalsrc update-rc.d
EXTERNALSRC = "${AXEFORGE_SRC}/ports/nano3s"
EXTERNALSRC_BUILD = "${WORKDIR}/build"

RDEPENDS:${PN} = "curl"
RCONFLICTS:${PN} = "miner-web"

do_compile() {
    ${CC} ${CFLAGS} -I${S}/third_party -c ${S}/third_party/cJSON.c -o cJSON.o
    ${CXX} ${CXXFLAGS} -std=c++17 -I${S}/third_party -I${S}/src \
        ${S}/src/axeforged.cpp ${S}/src/http.cpp ${S}/src/avalon.cpp cJSON.o \
        ${LDFLAGS} -lpthread -o axeforged
    gzip -9 -n -c ${AXEFORGE_SRC}/main/web/index.html > index.html.gz
}

do_install() {
    install -d ${D}${sbindir} ${D}${datadir}/axeforge/skeleton ${D}${sysconfdir}/init.d
    install -m 0755 axeforged ${D}${sbindir}/axeforged
    install -m 0644 index.html.gz ${D}${datadir}/axeforge/
    install -m 0644 ${S}/skeleton/*.json ${D}${datadir}/axeforge/skeleton/
    install -m 0755 ${S}/install/axeforge.init ${D}${sysconfdir}/init.d/axeforge
}

FILES:${PN} += "${datadir}/axeforge"
INITSCRIPT_NAME = "axeforge"
INITSCRIPT_PARAMS = "defaults 91 09"
