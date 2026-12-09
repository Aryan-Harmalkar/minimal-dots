# ndepth: depth maps for nwall's "subject first" reveal. Needs ONNX Runtime (Arch: onnxruntime-cpu); make model
# fetches the 50 MB model once into $XDG_DATA_HOME/niri-dots/models.
# $(PREFIX)/bin must be on $PATH: nwall runs it by name
PREFIX   ?= $(HOME)/.local
MODELS   ?= $(or $(XDG_DATA_HOME),$(HOME)/.local/share)/niri-dots/models
MODEL_URL = https://huggingface.co/onnx-community/depth-anything-v2-small/resolve/main/onnx/model_fp16.onnx
ORT      := $(or $(shell pkg-config --cflags libonnxruntime 2>/dev/null),-I/usr/include/onnxruntime)
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -I../common $(shell pkg-config --cflags cairo libturbojpeg) $(ORT)
LDLIBS   := $(shell pkg-config --libs cairo libturbojpeg) -lonnxruntime

ndepth: ndepth.cpp $(wildcard ../common/*.hpp)
	$(CXX) $(CXXFLAGS) -o $@ ndepth.cpp $(LDLIBS)

test: ndepth
	./ndepth --selftest

model:
	mkdir -p $(MODELS)
	test -f $(MODELS)/depth-anything-v2-small-fp16.onnx || \
		(curl -L --fail -o $(MODELS)/depth-anything-v2-small-fp16.onnx.part $(MODEL_URL) && \
		 mv $(MODELS)/depth-anything-v2-small-fp16.onnx.part $(MODELS)/depth-anything-v2-small-fp16.onnx)

install: ndepth
	install -Dm755 ndepth $(DESTDIR)$(PREFIX)/bin/ndepth

clean:
	rm -f ndepth

.PHONY: test model install clean
