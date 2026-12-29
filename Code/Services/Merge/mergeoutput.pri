# Standalone destination guard: shared by text Save As, merge and reports.
# It does not depend on mergeengine or the text document implementation.
!contains(CONFIG, lqcompare_mergeoutput_included) {
    CONFIG += lqcompare_mergeoutput_included
    INCLUDEPATH += $$PWD
    HEADERS += $$PWD/mergeoutput.h
    SOURCES += $$PWD/mergeoutput.cpp
}
