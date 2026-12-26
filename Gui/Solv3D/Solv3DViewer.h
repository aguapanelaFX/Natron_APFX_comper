/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D view: lives inside a Viewer (2D / 3D switch in the viewer toolbar, Tab toggles).
// Shows the 3D scene upstream of the viewer input; the selected 3D nodes are highlighted (dim yellow edges),
// selected nodes that are not connected show as a template (shaded, semi transparent, dim yellow edges).
// Maya navigation: Alt+LMB tumble, Alt+MMB track, Alt+RMB dolly, wheel zoom. Keys: F frame, X / Shift+X
// right / left, C / Shift+C top / bottom, Z / Shift+Z front / back, V perspective, H look through the
// selected camera. Click picks geometry (selects its node), Shift+click adds.
// Textures are drawn from small preview renders (made in the background, at most 512 px).

#ifndef SOLVFX_SOLV3DVIEWER_H
#define SOLVFX_SOLV3DVIEWER_H

#include "Global/Macros.h"
#include "Global/GlobalDefines.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>

#include <QOpenGLWidget>
#include <QWidget>

#include "Engine/EngineFwd.h"
#include "Gui/Solv3D/SolvSplatGL.h"
#include "Engine/Solv3D/SolvScanline.h"
#include "Engine/Solv3D/SolvBvh.h"
#include "Engine/Solv3D/SolvScene.h"
#include "Engine/Solv3D/SolvSurveyGeo.h"
#include "Gui/GuiFwd.h"

class QComboBox;
class QPainter;
class QToolButton;
class QTimer;

NATRON_NAMESPACE_ENTER

struct Solv3DTexJob;

class Solv3DGLWidget
    : public QOpenGLWidget
{
public:
    explicit Solv3DGLWidget(QWidget* parent);
    virtual ~Solv3DGLWidget();

    // main scene (upstream of the viewer) and template scene (selected, not connected)
    void setScenes(const Solv3D::Scene& main, const Solv3D::Scene& templ, const std::set<std::string>& selectedNodes);
    void setLookThrough(const std::string& camPath);
    const std::string& lookThrough() const { return _lookThrough; }
    void setLocked(bool l) { _locked = l; }
    void setDisplayOverride(int mode) { _displayOverride = mode; update(); } // -1 = as set on the nodes
    void setGrid(bool g) { _grid = g; update(); }
    // 0 perspective, 1 top, 2 bottom, 3 front, 4 back, 5 right, 6 left
    // sorted again, or new light on them: paint
    bool splatsReady() { return _splatGl.ready() || splatLightReady(); }
    void setPreset(int p);
    int preset() const { return _preset; }
    void frameAll();
    void setTime(double t) { _time = t; }
    bool texturePending() const { return (bool)_job; } // a preview render is running: repaint when it lands

    // manipulator (Q select, W move, E rotate, R scale; Insert / hold D pivot edit) on the selected node
    struct Xform
    {
        Solv3D::Vec3 translate, rotate, scale = Solv3D::Vec3(1, 1, 1), pivot;
        double uniform = 1.;
        int rotOrder = 0;   // the node's rotation order (0 XYZ .. 5 ZYX)
    };
    void setGizmo(bool on, const Solv3D::Mat4& parentWorld, const Solv3D::Mat4& world, const Solv3D::Vec3& pivot,
                  const std::string& node = std::string(), const Solv3D::Mat4& frame = Solv3D::Mat4());
    void setManipMode(int m);
    int manipMode() const { return _manipMode; }
    void cycleSpace();                       // local -> global -> view
    int space() const { return _space; }
    void frameSelected();
    std::function<bool(Xform* out)> onManipBegin;                      // current knob values
    // 1 translate 2 rotate 3 scale 4 uniform 5 pivot
    std::function<void(int what, const Solv3D::Vec3& v, double uniform)> onManipSet;
    std::function<void(int mode)> onManipModeChanged;
    std::function<void(int space)> onSpaceChanged;
    std::function<void()> onManipEnd;                                    // drag finished (undo step)

    std::function<void(const std::string& node, bool add)> onPick;     // click on geometry
    std::function<void(int preset)> onPresetChanged;                     // keys changed the view
    std::function<void()> onLookThroughSelected;                         // H
    std::function<void()> onLeaveCamera;                                 // navigation left the camera view

    // geometry editing (EditGeo): what is picked on the shown meshes, one mesh at a time
    enum Component { eCompObject = 0, eCompPoints, eCompEdges, eCompFaces };
    struct EditMesh { std::string path; std::shared_ptr<Solv3D::Mesh> mesh; Solv3D::Mat4 world; };
    void setComponents(int component, const std::vector<EditMesh>& meshes); // eCompObject: off
    void setPickedFaces(const std::vector<int>& faces);
    void clearPicked();
    const std::string& pickedPath() const { return _pickPath; }
    std::vector<int> pickedPoints() const;       // points of whatever is picked, that exist
    const std::vector<int>& pickedFaces() const { return _pickFaces; }
    // frame of the picked faces in the mesh (Y = average normal), identity for the rest
    Solv3D::Mat4 pickedFrame() const;
    std::function<void()> onComponentsPicked;

    // cutting splats (SplatCrop): a rectangle over the view. kind 0 remove, 1 keep only, 2 bring back; -1..1, y up
    void setCutMode(bool on) { _cutMode = on; if (!on && _component == eCompObject) { _rubber = false; } update(); }
    std::function<void(int kind, const Solv3D::Mat4& clip, double x0, double y0, double x1, double y1)> onCut;

    // survey points of a camera tracker on its model: shown with their track number; with a track selected a click on
    // the model places it
    struct SurveyMark { int track; Solv3D::Vec3 pos; bool selected; };
    void setSurvey(const std::shared_ptr<Solv3D::SurveyGeo>& geo, const std::vector<SurveyMark>& marks, int track,
                   Solv3D::SurveyGeo::Snap snap);
    // lines of the tracker with their edge, and the one that waits for a click on its edge (0 = none)
    struct SurveyEdge { int line; Solv3D::Vec3 a, b; };
    void setSurveyLines(const std::vector<SurveyEdge>& edges, int line);
    std::function<void(const Solv3D::Vec3& a, const Solv3D::Vec3& b)> onSurveyEdge;
    std::function<void(const Solv3D::Vec3& p)> onSurveyPlace;

protected:
    virtual void initializeGL() OVERRIDE FINAL;
    virtual void paintGL() OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void wheelEvent(QWheelEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void focusOutEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void enterEvent(QEvent* e) OVERRIDE FINAL;
    virtual bool focusNextPrevChild(bool) OVERRIDE FINAL { return false; } // Tab reaches the viewer

private:
    void viewMatrices(Solv3D::Mat4* proj, Solv3D::Mat4* view) const;
    void drawScene(const Solv3D::Scene& s, const Solv3D::Mat4& V, bool templ);
    unsigned int textureFor(const std::shared_ptr<void>& handle); // GL texture id, 0 = not ready
    void pollTextures();
    std::string pick(const QPoint& p) const;
    void drawCameraIcon(bool sel, double ha, double va, double fl);
    void drawLightIcon(bool sel, const Solv3D::Light& L);
    bool screenPoint(const Solv3D::Vec3& w, double* x, double* y) const; // widget pixels, y down
    void mouseRay(const QPoint& p, Solv3D::Vec3* o, Solv3D::Vec3* d) const;

    // manipulator internals (see the manipulator spec)
    enum Part { ePartNone = -1, ePartX = 0, ePartY, ePartZ, ePartPlaneX, ePartPlaneY, ePartPlaneZ, ePartCenter, ePartFree };
    int tool() const { return _pivotMode ? 4 : _manipMode; } // 4 = pivot
    bool gizmoVisible() const { return _gizmoOn && !_cutMode && ( (_manipMode != 0) || _pivotMode ); }
    void gizmoAxes(Solv3D::Vec3 ax[3]) const;                 // unit world axes for the current tool / space
    double gizmoLength() const;                                // L (world units, constant on screen)
    Solv3D::Vec3 eyePos() const;
    int hitPart(const QPoint& p) const;
    void drawGizmo2D(QPainter& p);
    void drawHud(QPainter& p);
    void beginManip(int part, const QPoint& pos);
    void dragManip(const QPoint& pos);
    void endManip();
    void buildSnapData();
    bool snapTarget(const QPoint& mouse, Solv3D::Vec3* target) const;
    std::string snapLabel() const;
    bool held(int key) const { return _held.count(key) != 0; }
    void centrePivot();

    Solv3D::Scene _scene, _templ;
    std::set<std::string> _selected;
    std::string _lookThrough;
    bool _locked = false;
    int _displayOverride = -1;
    bool _grid = true;
    int _preset = 0;
    double _time = 0.;
    // orbit camera (Maya default persp view: 1 unit = 1 cm)
    double _yaw = 45., _pitch = -27.9, _dist = 45.;
    Solv3D::Vec3 _target;
    int _dragMode = 0; // 1 tumble, 2 track, 3 dolly
    QPoint _last, _pressPos;
    bool _moved = false;

    // manipulator
    int _manipMode = 1, _lastTool = 1;
    int _space = 0;                  // 0 local, 1 global, 2 view
    bool _pivotMode = false, _pivotByD = false;
    double _handleScale = 1.;
    int _activePart[5] = { ePartCenter, ePartCenter, ePartFree, ePartCenter, ePartCenter }; // per tool (4 = pivot)
    std::set<int> _held;             // keys held down
    bool _snapGrid = false;          // grid snap always on (right-click menu)
    bool _gizmoOn = false;
    std::string _gNode;
    Solv3D::Mat4 _gParent, _gWorld;
    Solv3D::Vec3 _gPivot, _gOrigin;
    int _gHot = ePartNone, _gDrag = ePartNone;
    bool _gMiddle = false;           // dragging with the middle button (active part)
    // drag start
    Xform _gStart;
    QPoint _gMouse0;
    Solv3D::Mat4 _gParent0, _gWorld0;
    Solv3D::Vec3 _gC0, _gAx0[3], _gHit0;
    double _gL0 = 1., _gSx0 = 0., _gSy0 = 0., _gSegX = 0., _gSegY = 0.;
    Solv3D::Vec3 _gLiveAx[3];        // rotate: axes following the drag
    bool _gLive = false;
    std::map<int, QPoint> _keyDown;  // view keys: switch the view on release when not used for snapping
    bool _keyUsed = false;
    // snapping data (world, built at drag start)
    std::vector<Solv3D::Vec3> _snapPts, _snapFaces;
    std::vector<std::pair<Solv3D::Vec3, Solv3D::Vec3> > _snapEdges;
    std::vector<double> _snapPtsScr, _snapFacesScr, _snapEdgesScr; // screen x, y pairs

    // geometry editing
    struct CompView // screen positions and what hides what, made when needed
    {
        std::vector<double> x, y, z; // widget pixels, distance; z < 0: behind the camera
        std::vector<char> seen;      // filled one by one: 0 unknown, 1 visible, 2 hidden
    };
    const EditMesh* editMesh(const std::string& path) const;
    void projectMesh(const EditMesh& m, CompView* out) const;
    bool pointSeen(const EditMesh& m, CompView* v, int point) const;
    int faceUnder(const QPoint& p, std::string* path) const;
    void pickComponents(const QRect& r, bool click, bool add, bool remove);
    void drawComponents(const Solv3D::Mat4& V);
    bool surveySnap(const QPoint& p, Solv3D::SurveyGeo::Hit* out);
    std::vector<SurveyEdge> _svEdges;
    int _svLine = 0;
    void drawSurvey(QPainter& p);
    std::shared_ptr<Solv3D::SurveyGeo> _svGeo;
    std::vector<SurveyMark> _svMarks;
    int _svTrack = 0;
    Solv3D::SurveyGeo::Snap _svSnap = Solv3D::SurveyGeo::eSnapVertex;
    Solv3D::SurveyGeo::View _svView;    // of _svViewGeo from _svViewMat
    Solv3D::Mat4 _svViewMat;
    QSize _svViewSize;
    std::shared_ptr<Solv3D::SurveyGeo> _svViewGeo;
    bool _svHot = false;                // there is something to snap to under the mouse
    Solv3D::SurveyGeo::Hit _svHotHit;
    int _component = 0;
    std::vector<EditMesh> _editMeshes;
    std::shared_ptr<Solv3D::Bvh> _editBvh;      // all the edited meshes, world space
    std::vector<std::pair<int, int> > _editBvhFace; // triangle -> mesh, face
    std::string _pickPath;
    std::vector<int> _pickPoints, _pickFaces;
    std::vector<std::pair<int, int> > _pickEdges;
    bool _rubber = false, _cutMode = false;
    QPoint _rubberFrom;
    Solv3D::Mat4 _gFrame;            // axes of the handle inside the node (picked faces)

    // texture previews (key: the image node)
    struct Tex
    {
        unsigned int id = 0;
        U64 hash = 0;
        double time = -1e30;
        bool pending = false;
        bool keep = false;                              // environment of a light: the picture stays here too
        std::shared_ptr<Solv3D::TexImage> image;
    };
    std::map<const void*, Tex> _tex;

    // GPU mesh cache: triangulated vertex buffers keyed by mesh content (survives scene rebuilds)
    struct GpuMesh
    {
        unsigned int vbo = 0, lineVbo = 0;
        int triVerts = 0, lineVerts = 0;
        bool hasN = false, hasUV = false;
        int lastUse = 0;
    };
    std::map<U64, GpuMesh> _gpu;
    std::map<const Solv3D::Mesh*, U64> _meshKey; // mesh of the current scenes -> content key
    int _frameNo = 0;
    U64 meshKey(const Solv3D::Mesh* m);
    GpuMesh* gpuMesh(const Solv3D::Mesh& m);
    void indexMeshes(const Solv3D::Scene& s, std::map<const Solv3D::Mesh*, U64>* out);
    std::shared_ptr<Solv3DTexJob> _job;

    // splats: drawn after the surfaces
    Solv3D::SplatGL _splatGl;
    struct SplatDraw { std::shared_ptr<Solv3D::Mesh> mesh; Solv3D::Mat4 world; int mode; bool selected, templ; double z; };
    std::vector<SplatDraw> _splatDraw;
    void drawSplats(const Solv3D::Mat4& P, const Solv3D::Mat4& V);
    // the lights and shadows of the scene on them, worked out in the background when something changes
    struct SplatLightJob;
    void lightSplats();
    bool splatLightReady() const;
    std::shared_ptr<SplatLightJob> _lightJob;
    std::vector<Solv3D::SplatLighting> _splatLight;
    U64 _lightKey = 0;
};

class Solv3DView
    : public QWidget
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    Solv3DView(ViewerTab* viewer, Gui* gui);
    virtual ~Solv3DView();

    void setPreset(int p);
    std::function<void(int preset)> onPresetChanged;

public Q_SLOTS:
    void refresh();
    void onLookThroughChanged(int);
    void onDisplayChanged(int);
    void onGridToggled(bool);
    void onLockToggled(bool);
    void onFrameClicked();
    void onManipButton();
    void onComponentButton();

private:
    void lookThroughSelected();
    void pickNode(const std::string& name, bool add);
    NodePtr gizmoNode() const;
    std::string _gizmoNode;
    std::string _surveyNode;    // the camera tracker shown with its model
    // geometry editing: the EditGeo node that is selected
    EffectInstancePtr editGeoOf(const std::string& node) const;
    void setComponent(int c);
    int _component = 0;
    std::string _editNode;
    int _editSerial = -1;
    std::string _editBefore;         // steps before the drag
    Solv3D::Mat4 _editFrame;
    bool _editPivot = false;
    Solv3D::Vec3 _editPivotPoint;    // middle of the picked points, in the mesh
    Solv3DGLWidget::Xform _editNow;
    std::vector<int> _editPoints;
    std::string _editPath;
    QToolButton* _compBtn[4];
    // cutting splats: the SplatCrop node that is selected
    QToolButton* _cutBtn;
    std::string _cropNode;
    Solv3D::Mat4 _cropView;          // world of the view -> world of that node
    Solv3DGLWidget::Xform _manipStart;
    int _manipWhat = 0;

    ViewerTab* _viewer;
    Gui* _gui;
    Solv3DGLWidget* _gl;
    QComboBox* _view;
    QComboBox* _display;
    QToolButton* _lock;
    QToolButton* _gridBtn;
    QToolButton* _manipBtn[4];
    QToolButton* _spaceBtn;
    QTimer* _timer;
    std::vector<std::string> _cams;
    U64 _lastSig = 0;   // scene inputs at the last rebuild: unchanged = no rebuild, no repaint
    int _idleTicks = 0;
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_SOLV3DVIEWER_H
