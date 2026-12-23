/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX CameraTracker node.
// Workflow, one step at a time (the artist stays in control):
//   1. Track: automatic features over the range (settings on the Settings tab, mask input
//      or source alpha to ignore moving things). Look at the tracks, change settings,
//      track again if needed.
//   2. User tracks (optional): Ctrl+Alt+click adds one, track it forward / backward.
//   3. Solve, refine with the error tools, re-solve, create camera / scene (next phases).
// The plate passes through unchanged. Track data is stored in the project.

#ifndef SOLVFX_SOLVCAMERATRACKER_H
#define SOLVFX_SOLVCAMERATRACKER_H

#include "Global/Macros.h"

#include <atomic>
#include <mutex>
#include <thread>
#include <set>

#include "Engine/Solv3D/Solv3DNodes.h"
#include "Engine/Solv3D/CamTrack/SolvTrack2D.h"
#include "Engine/Solv3D/CamTrack/SolvSolve.h"
#include "Engine/Solv3D/SolvSurveyGeo.h"

#define PLUGINID_SOLV3D_CAMERATRACKER "com.aguapanelafx.solv3d.CameraTracker"
#define PLUGINID_SOLV3D_POINTCLOUD "com.aguapanelafx.solv3d.PointCloud"

NATRON_NAMESPACE_ENTER

class Solv3DCameraTracker
    : public Solv3DNode
{
public:
    explicit Solv3DCameraTracker(NodePtr n);
    virtual ~Solv3DCameraTracker();

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DCameraTracker(n); }

    virtual bool is3D() const OVERRIDE FINAL { return false; }
    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_CAMERATRACKER; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "CameraTracker"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 3; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 2 ? "geo" : (i == 1 ? "mask" : "src"); }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double, Solv3D::Scene*) OVERRIDE FINAL {}
    virtual bool isIdentity(double time, const RenderScale & scale, const RectI & roi, ViewIdx view, double* inputTime, ViewIdx* inputView, int* inputNb) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time, const RenderScale & scale, const RectD & outputRoD, const RectD & renderWindow, ViewIdx view, RoIMap* ret) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool hasOverlay() const OVERRIDE FINAL { return true; }
    virtual void drawOverlay(double time, const RenderScale & renderScale, ViewIdx view) OVERRIDE FINAL;
    virtual bool onOverlayPenDown(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp, PenType pen) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenMotion(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenUp(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayKeyDown(double time, const RenderScale & renderScale, ViewIdx view, Key key, KeyboardModifiers modifiers) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayKeyUp(double time, const RenderScale & renderScale, ViewIdx view, Key key, KeyboardModifiers modifiers) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayFocusLost(double time, const RenderScale & renderScale, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // ---- survey on a model (geo input), used by the 3D viewer too. Main thread only.
    struct SurveyMark
    {
        int track;
        Solv3D::Vec3 pos;
        bool selected;
    };
    bool surveyScene(double time, Solv3D::Scene* scene);                    // the model, false when there is none
    std::shared_ptr<Solv3D::SurveyGeo> surveyGeo(double time);              // the same, ready for snapping
    std::vector<SurveyMark> surveyMarks() const;
    int surveyTrack() const;                                                // the selected track, 0 = none or several
    Solv3D::SurveyGeo::Snap surveySnap() const;
    void placeSelectedTrack(const Solv3D::Vec3& p);                         // it becomes a survey point there
    bool solvedCamera(double time, Solv3D::Mat4* world, Solv3D::Camera* cam) const; // scene setup applied
    // line drawn on the plate that is selected (1, 2, ...), 0 = none: a click on an edge of the model gives it that edge
    int surveyLineSelected() const { return _svLineSel; }
    void matchSelectedLine(const Solv3D::Vec3& a, const Solv3D::Vec3& b);
    const std::vector<SolvTrack::SurveyLine>& surveyLines() const { return _svLines; }
    // undo: puts back tracks (by id; without 'track': removed) and the survey
    struct TrackState
    {
        int id;
        std::shared_ptr<SolvTrack::Track> track;
    };
    void restoreTracks(const std::vector<TrackState>& states);
    void restoreSurvey(const std::string& points, const std::string& lines);
    U64 surveyState() const;                                                // changes with anything above

private:
    enum JobKind
    {
        eJobAuto = 0,
        eJobUserForward,
        eJobUserBackward,
        eJobRetrack,
        eJobSolve,
        eJobRefine,
        eJobSurvey,     // solve in the space of the known points
        eJobLineUp      // the same for the current frame only
    };

    SolvTrack::TrackSettings readSettings() const;
    void frameRange(int* first, int* last);
    void plateRect(RectD* r);
    void startJob(JobKind kind);
    void stopJob();
    void onJobDone(SolvTrack::TrackSet result, QString message);
    void setStatus(const std::string& s);
    void loadData();
    void saveData();
    void refreshInfo();
    void deleteSelected();
    void clearTracks();
    void addUserTrack(double canonX, double canonY, int frame);
    // solve
    SolvTrack::SolveSettings solveSettings() const;
    void onSolveDone(SolvTrack::TrackSet tracks, SolvTrack::SolveResult result, QString message);
    void loadSolve();
    void saveSolve();
    void clearSolve();
    void writeOutputs();
    void deleteRejected(bool unsolvedOnly);
    void applyTrackPreset(int i);
    void exportCamera();
    double pxPerMm() const;
    // lens from straight lines
    void loadLensLines();
    void saveLensLines();
    void calculateLensFromLines();
    NodePtr exportLens(bool undistort);
    void createCardFromSelection();
    void exportColmap();
    void sceneTransform(Solv3D::Mat4* R, double* scale, Solv3D::Vec3* T) const;
    // survey: known positions, one text line per track (track x y z tolerance)
    std::vector<SolvTrack::SurveyPoint> surveyPoints() const;
    void writeSurveyPoints(const std::vector<SolvTrack::SurveyPoint>& pts);
    void setSurveyFromFields(bool remove);
    void showSurveyOf(int track);
    void projectOntoModel(bool all);
    void loadSurveyLines();
    void saveSurveyLines();
    void deleteSurveyLines(bool all);
    void importSurvey();
    void exportSurvey();
    void pushTracksUndo(const std::vector<TrackState>& before, const std::string& what);
    std::vector<TrackState> trackStates(const std::set<int>& ids) const;   // _setLock taken by the caller
    void selectInBox(bool add);
    void liveLineUp();
    bool cameraFrame(int* frame) const;     // frame of the solve to use there (a single camera serves every frame)
    void drawModel(int frame);
    Solv3D::SurveyGeo::View cameraView(int frame) const;
    // scene setup
    std::vector<int> selectedSolved(std::vector<Solv3D::Vec3>* rawPts);
    void sceneFromSelection(int action);   // 0 ground plane, 1 origin, 2 x axis, 3 scale
    void resetScene();
    Solv3D::Mat4 sceneRotation() const;
    void setSceneRotation(const Solv3D::Mat4& R);
    NodePtr createPointCloud(bool linked);
    NodePtr createCamera(bool linked);
    // canonical <-> track image coordinates
    void toCanon(double x, double y, double* cx, double* cy) const;
    void fromCanon(double cx, double cy, double* x, double* y) const;

    // data
    SolvTrack::TrackSet _set;
    SolvTrack::SolveResult _solve;
    struct LensLine
    {
        int frame = 0;
        std::vector<std::pair<double, double> > pts;   // track image coordinates (y down)
    };
    std::vector<LensLine> _lensLines;
    bool _lineOpen;         // the last lens line still takes points
    mutable std::mutex _setLock;
    std::thread _worker;
    std::atomic<bool> _abort;
    std::atomic<bool> _running;
    int _selTrack;          // last clicked track id (0 = none)
    std::set<int> _selSet;  // selected tracks (Shift+click adds)
    bool _shift;
    int _dragTrack;         // user track being moved
    bool _ctrl, _alt;
    bool _saving;           // saveData() is writing the data knob
    // box selection (canonical coordinates)
    bool _box = false;
    double _boxX0 = 0, _boxY0 = 0, _boxX1 = 0, _boxY1 = 0;
    std::vector<TrackState> _dragBefore;    // the track before a drag, or none for a new one
    // survey lines
    std::vector<SolvTrack::SurveyLine> _svLines;
    int _svLineSel = 0;
    bool _svLineDrag = false;
    bool _liveAgain = false;    // something changed while the live line up was running
    // the model
    std::shared_ptr<Solv3D::SurveyGeo> _geo;
    U64 _geoHash = 0;
    double _geoTime = 0;
    std::vector<float> _wire;   // its lines on the plate, for _wireKey
    U64 _wireKey = 0;

    // knobs
    KnobButtonWPtr _track, _stop, _clear, _trackFwd, _trackBack, _deleteTrack;
    KnobChoiceWPtr _rangeMode, _maskMode, _userMode, _display;
    KnobIntWPtr _first, _last, _numFeatures, _patternSize, _searchSize, _minLength, _tail, _gridCells;
    KnobDoubleWPtr _detThreshold, _minSeparation, _trackThreshold, _rekeyThreshold, _fbThreshold;
    KnobBoolWPtr _affine, _gain;
    KnobStringWPtr _status, _info, _data;
    // solve
    KnobChoiceWPtr _motion, _focalMode, _preset, _lensMode;
    KnobDoubleWPtr _filmBack, _focalMm, _focalTol, _k1, _k2, _lensCenter;
    KnobBoolWPtr _solveCenter, _drawLensLines;
    KnobButtonWPtr _newLensLine, _clearLensLines, _calcLens;
    KnobStringWPtr _lensLinesData;
    KnobButtonWPtr _solveBtn, _refineBtn, _clearSolveBtn, _retrackBtn;
    KnobChoiceWPtr _trackPreset;
    KnobDoubleWPtr _adaptive, _merge;
    KnobBoolWPtr _bothWays;
    KnobStringWPtr _solveData;
    // refine
    KnobDoubleWPtr _solveError, _maxTrackError, _errorCurve, _countCurve;
    KnobIntWPtr _refineMinLength;
    KnobButtonWPtr _deleteRejectedBtn, _deleteUnsolvedBtn;
    KnobBoolWPtr _showSolved;
    // output
    KnobDoubleWPtr _oTranslate, _oRotate, _oFocal, _oHAperture, _oVAperture, _oK1, _oK2, _oCenter, _sceneScale;  // _sceneScale: Scene tab
    KnobChoiceWPtr _exportMode;
    KnobBoolWPtr _exportLinked;
    KnobButtonWPtr _createBtn;
    KnobStringWPtr _outPoints;
    // scene
    KnobDoubleWPtr _scTranslate, _scRotate, _scDistance;
    KnobButtonWPtr _btnGround, _btnOrigin, _btnXAxis, _btnScale, _btnResetScene, _btnCard;
    KnobChoiceWPtr _rsMode;
    KnobDoubleWPtr _rsReadout, _oReadout;
    // survey
    KnobDoubleWPtr _svPosition, _svTolerance;
    KnobButtonWPtr _btnSvSet, _btnSvRemove, _btnSvSolve, _btnSvLineUp;
    KnobStringWPtr _svPoints, _svStatus;
    KnobChoiceWPtr _svSnap, _svModel;
    KnobButtonWPtr _btnSvProject, _btnSvProjectAll;
    KnobBoolWPtr _svLive, _svDrawLines;
    KnobButtonWPtr _btnSvLineDelete, _btnSvLineClear, _btnSvImport, _btnSvExport;
    KnobStringWPtr _svLinesData, _svName;
    KnobOutputFileWPtr _svFile;
    KnobBoolWPtr _svUsed;       // the current solve comes from the survey: refine keeps it there
    KnobPathWPtr _colmapFolder;
    KnobStringWPtr _colmapNames;
    KnobButtonWPtr _colmapBtn;
};

// point cloud from a camera solve: the points knob is linked to (or a copy of) the tracker's points
class Solv3DPointCloud
    : public Solv3DNode
{
public:
    explicit Solv3DPointCloud(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DPointCloud(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_POINTCLOUD; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "PointCloud"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 0; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return ""; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

    KnobStringPtr pointsKnob() const { return _points.lock(); }

private:
    Solv3DPrimKnobs _prim;
    Solv3DXformKnobs _xf;
    Solv3DGeoKnobs _geo;
    KnobStringWPtr _points;
    KnobDoubleWPtr _pointSize;
    std::mutex _cacheLock;
    std::string _cacheText;
    std::shared_ptr<Solv3D::Mesh> _cacheMesh;
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_SOLVCAMERATRACKER_H
