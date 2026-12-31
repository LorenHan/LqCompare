!contains(CONFIG, lqcompare_text_included) {
    CONFIG += lqcompare_text_included
    INCLUDEPATH += $$PWD
    HEADERS += $$PWD/movedlines.h
    SOURCES += $$PWD/movedlines.cpp
    HEADERS += $$PWD/textdocument.h $$PWD/textdiff.h $$PWD/linesimilarity.h $$PWD/linereplacements.h $$PWD/compareconclusion.h $$PWD/intraline.h
    SOURCES += $$PWD/textdocument.cpp $$PWD/textdiff.cpp $$PWD/linesimilarity.cpp $$PWD/linereplacements.cpp $$PWD/compareconclusion.cpp
    # 保存与合并输出共用目标文件快照检查。
    include($$PWD/../Merge/mergeoutput.pri)
}
