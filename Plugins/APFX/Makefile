# APFX.ofx.bundle: the APFX nodes for SOLVFX.
#   make OFX_ROOT=<path to libs/OpenFX> BUNDLE_ARCH=Win64|Linux-x86-64 [CXX=...]
# Builds APFX.ofx with the OpenFX Support library and creates APFX.ofx.bundle here.

OFX_ROOT ?= ../../libs/OpenFX
CXX ?= g++
OPTFLAG ?= -O3 -fno-math-errno
UNAME_S := $(shell uname -s)

ifeq ($(OS),Windows_NT)
  BUNDLE_ARCH ?= Win64
  EXE = .exe
  HELPER_LIBS = -static -lshell32
  LDFLAGS_OS = -shared -static-libgcc -static-libstdc++ -Wl,--build-id -lopengl32
  CXXFLAGS_OS = -DWIN32 -D_WINDOWS -DNOMINMAX
else ifneq (,$(findstring MINGW,$(UNAME_S)))
  BUNDLE_ARCH ?= Win64
  EXE = .exe
  HELPER_LIBS = -static -lshell32
  LDFLAGS_OS = -shared -static-libgcc -static-libstdc++ -Wl,--build-id -lopengl32
  CXXFLAGS_OS = -DWIN32 -D_WINDOWS -DNOMINMAX
else
  BUNDLE_ARCH ?= Linux-x86-64
  HELPER_LIBS = -ldl
  LDFLAGS_OS = -shared -Wl,-Bsymbolic -Wl,--version-script=$(OFX_ROOT)/Support/include/linuxSymbols -lGL
  CXXFLAGS_OS = -fPIC -fvisibility=hidden
endif

DEFS = -DOFX_EXTENSIONS_NUKE -DOFX_EXTENSIONS_NATRON -DOFX_EXTENSIONS_VEGAS -DOFX_SUPPORTS_PARAMETRIC \
       -DOFX_SUPPORTS_MULTITHREAD -DOFX_SUPPORTS_OPENGLRENDER -DOFX_SUPPORTS_DIALOG -DOFX_EXTENSIONS_RESOLVE
INCS = -I$(OFX_ROOT)/include -I$(OFX_ROOT)/Support/include -I$(OFX_ROOT)/Support/Plugins/include -INoise -IDefocus -ICommon -IGpu -I$(OFX_ROOT)/include/nuke
CXXFLAGS += -std=c++11 $(OPTFLAG) $(CXXFLAGS_OS) $(DEFS) $(INCS) -Wall

SUPPORT_SRC = $(addprefix $(OFX_ROOT)/Support/Library/, ofxsCore.cpp ofxsImageEffect.cpp ofxsInteract.cpp ofxsLog.cpp \
              ofxsMultiThread.cpp ofxsParams.cpp ofxsProperty.cpp ofxsPropertyValidation.cpp)
SRC = Noise/APFXNoise.cpp Defocus/APFXDefocus.cpp EdgeExtend/APFXEdgeExtend.cpp Glow/APFXExpoGlow.cpp DifScreen/APFXDifScreen.cpp Copy/APFXCopy.cpp Retime/APFXRetime.cpp STMapGradient/APFXSTMapGradient.cpp Cryptomatte/APFXCryptomatte.cpp GradeEdge/APFXGradeEdge.cpp Vignette/APFXVignette.cpp Halation/APFXHalation.cpp ChromaticAberration/APFXChromaticAberration.cpp Toe/APFXToe.cpp Remove/APFXRemove.cpp Keyer/APFXKeyer.cpp Grain/APFXGrain.cpp Look/APFXLook.cpp Convolve/APFXConvolve.cpp ZDefocus/APFXZDefocus.cpp PMatte/APFXPMatte.cpp FlowRetime/APFXFlowRetime.cpp VectorBlend/APFXVectorBlend.cpp ScreenKey/APFXScreenKey.cpp ContactSheet/APFXContactSheet.cpp Crop/APFXCrop.cpp Despill/APFXDespill.cpp MotionVectors/APFXMotionVectors.cpp MotionBlur/APFXMotionBlur.cpp VectorWarp/APFXVectorWarp.cpp Inpaint/APFXInpaint.cpp Particles2D/APFXParticles2D.cpp AllTracker/APFXAllTracker.cpp AllTracker/APFXAllTrackerTools.cpp \
      Gpu/APFXGpu.cpp Gpu/APFXGpuImage.cpp Gpu/APFXGpuMotion.cpp

BUILD = build-$(BUNDLE_ARCH)
OBJS = $(addprefix $(BUILD)/, $(notdir $(SRC:.cpp=.o)) $(notdir $(SUPPORT_SRC:.cpp=.o)))

vpath %.cpp . Noise Defocus EdgeExtend Glow DifScreen Copy Retime STMapGradient Cryptomatte GradeEdge Vignette Halation ChromaticAberration Toe Remove Keyer Grain Look Convolve ZDefocus PMatte FlowRetime VectorBlend ScreenKey ContactSheet Crop Despill MotionVectors MotionBlur VectorWarp Inpaint Particles2D AllTracker Gpu $(OFX_ROOT)/Support/Library

all: APFX.ofx.bundle

$(BUILD)/%.o: %.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/APFX.ofx: $(OBJS)
	$(CXX) $(OBJS) $(LDFLAGS_OS) $(LDFLAGS) -o $@

# runs the AI model of APFX_AllTracker, a program of its own (needs the AI pack: tools/alltracker/make_pack.sh)
$(BUILD)/apfx_alltracker_run$(EXE): AllTracker/runner/apfx_alltracker_run.cpp
	@mkdir -p $(BUILD)
	$(CXX) -std=c++11 -O2 -DNOMINMAX -Wall $< -o $@ $(HELPER_LIBS)

APFX.ofx.bundle: $(BUILD)/APFX.ofx $(BUILD)/apfx_alltracker_run$(EXE) Info.plist
	rm -rf APFX.ofx.bundle
	mkdir -p APFX.ofx.bundle/Contents/$(BUNDLE_ARCH) APFX.ofx.bundle/Contents/Resources
	cp $(BUILD)/APFX.ofx APFX.ofx.bundle/Contents/$(BUNDLE_ARCH)/
	cp $(BUILD)/apfx_alltracker_run$(EXE) APFX.ofx.bundle/Contents/$(BUNDLE_ARCH)/
	cp Info.plist APFX.ofx.bundle/Contents/
	-cp Resources/*.png APFX.ofx.bundle/Contents/Resources/ 2>/dev/null || true

# changed headers build again what uses them
-include $(OBJS:.o=.d)

clean:
	rm -rf build-* APFX.ofx.bundle

.PHONY: all clean APFX.ofx.bundle
