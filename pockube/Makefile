CXX := g++
PREFIX ?= /usr/local
PKG_CONFIG ?= pkg-config
VERSION := 1.0.0

GLFW_CFLAGS := $(shell $(PKG_CONFIG) --cflags glfw3 2>/dev/null)
GLFW_LIBS := $(shell $(PKG_CONFIG) --libs glfw3 2>/dev/null)
ifeq ($(strip $(GLFW_LIBS)),)
    GLFW_LIBS := -lglfw
endif

COMMON_FLAGS := -std=c++20 -Wall -Wextra -Werror -Isrc $(GLFW_CFLAGS)
SAN_FLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
REL_FLAGS := -O2 -DNDEBUG
LDFLAGS := $(GLFW_LIBS) -lGL -lm

SRCS := src/main.cpp src/cube.cpp src/solver.cpp src/renderer.cpp src/gl_loader.cpp
TEST_SRCS := tests/test_pockube.cpp src/cube.cpp src/solver.cpp

all: pockube

pockube: $(SRCS)
	$(CXX) $(COMMON_FLAGS) $(REL_FLAGS) $(SRCS) -o pockube $(LDFLAGS)

sanitize: $(SRCS)
	$(CXX) $(COMMON_FLAGS) $(SAN_FLAGS) $(SRCS) -o pockube_san $(LDFLAGS)

test: $(TEST_SRCS)
	$(CXX) $(COMMON_FLAGS) $(SAN_FLAGS) $(TEST_SRCS) -o test_pockube
	./test_pockube

test-release: $(TEST_SRCS)
	$(CXX) $(COMMON_FLAGS) $(REL_FLAGS) $(TEST_SRCS) -o test_pockube_rel
	./test_pockube_rel

install: pockube
	install -Dm755 pockube "$(DESTDIR)$(PREFIX)/bin/pockube"
	install -Dm644 packaging/pockube.desktop "$(DESTDIR)$(PREFIX)/share/applications/pockube.desktop"
	install -Dm644 packaging/pockube.svg "$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/pockube.svg"
	install -Dm644 LICENSE "$(DESTDIR)$(PREFIX)/share/licenses/pockube/LICENSE"
	@if [ -z "$(DESTDIR)" ]; then \
		command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$(PREFIX)/share/applications" || true; \
		command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t -f "$(PREFIX)/share/icons/hicolor" || true; \
	fi

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/pockube"
	rm -f "$(DESTDIR)$(PREFIX)/share/applications/pockube.desktop"
	rm -f "$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/pockube.svg"
	rm -f "$(DESTDIR)$(PREFIX)/share/licenses/pockube/LICENSE"
	@if [ -z "$(DESTDIR)" ]; then \
		command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$(PREFIX)/share/applications" || true; \
		command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t -f "$(PREFIX)/share/icons/hicolor" || true; \
	fi

dist:
	tar --transform 's,^\.,pockube-$(VERSION),' \
		--exclude='./build*' --exclude='./dist' --exclude='./pockube' --exclude='./pockube_san' --exclude='./test_pockube*' \
		-czf pockube-$(VERSION).tar.gz .

clean:
	rm -f pockube pockube_san test_pockube test_pockube_rel pockube-*.tar.gz
	rm -rf build build-release dist

.PHONY: all sanitize test test-release install uninstall dist clean
