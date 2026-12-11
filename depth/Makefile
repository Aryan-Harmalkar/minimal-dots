# ndepth: depth maps for nwall's "subject first" reveal. Needs ONNX Runtime (Arch: onnxruntime-cpu); make model
# fetches the 50 MB model once into $XDG_DATA_HOME/niri-dots/models.
# $(PREFIX)/bin must be on $PATH: nwall runs it by name
PREFIX   ?= $(HOME)/.local
MODELS   ?= $(or $(XDG_DATA_HOME),$(HOME)/.local/share)/niri-dots/models
MODEL_URL = https://huggingface.co/onnx-community/depth-anything-v2-small/resolve/main/onnx/model_fp16.onnx
MODEL     = $(MODELS)/depth-anything-v2-small-fp16.onnx
# the file this was built and tested with: a different download (changed upstream, broken, tampered) is refused
MODEL_SHA256 = 2df6223f206b5164e21f664ace61dabeb9bb6a49b8b5a3e00510b4807d0f5b04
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
	test -f $(MODEL) || { curl -L --fail -o $(MODEL).part $(MODEL_URL) && \
		echo "$(MODEL_SHA256)  $(MODEL).part" | sha256sum -c --quiet && mv $(MODEL).part $(MODEL); } || \
		{ rm -f $(MODEL).part; echo "model: the download failed or its checksum differs"; exit 1; }
	echo "$(MODEL_SHA256)  $(MODEL)" | sha256sum -c --quiet || { echo "model: $(MODEL) differs; delete it and run make model again"; exit 1; }

install: ndepth
	install -Dm755 ndepth $(DESTDIR)$(PREFIX)/bin/ndepth

clean:
	rm -f ndepth

.PHONY: test model install clean
