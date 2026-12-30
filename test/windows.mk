# 在 build/win 运行，用应用自身的发布版对象单独链接每个 Qt 测试。
# mingw32-make -f ../../test/windows.mk check-one SOURCE=../../test/app/tst_save.cpp
include Makefile.Release

TEST_NAME := $(basename $(notdir $(SOURCE)))
TEST_OUT := checks/$(TEST_NAME)
TEST_QT := $(subst /bin/qmake.exe,,$(subst \,/,$(QMAKE)))
TEST_FLAGS := -DQT_TESTLIB_LIB -I$(TEST_QT)/include/QtTest -Ichecks -I$(dir $(SOURCE))

.PHONY: check-one
check-one: $(TEST_OUT).exe
	$(TEST_OUT).exe -o $(TEST_OUT).txt,txt $(ARGS)

$(TEST_OUT).exe: $(SOURCE) $(filter-out release/main.o,$(OBJECTS)) Makefile.Release
	@if not exist checks mkdir checks
	$(TEST_QT)/bin/moc.exe $(DEFINES) $(INCPATH) $(TEST_FLAGS) $(SOURCE) -o $(TEST_OUT).moc
	$(CXX) $(CXXFLAGS) -O0 $(INCPATH) $(TEST_FLAGS) -c $(SOURCE) -o $(TEST_OUT).o
	$(file >$(TEST_NAME).objects,$(filter-out release/main.o,$(OBJECTS)))
	$(LINKER) -mthreads -o $@ $(TEST_OUT).o @$(TEST_NAME).objects $(TEST_QT)/lib/libQt5Test.a $(LIBS)
