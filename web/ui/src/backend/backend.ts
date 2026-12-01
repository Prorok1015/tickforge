// Where the engine runs for the page. Every section asks a Backend for work and gets the
// same data back (report format v1, LiveView panels, recording summaries), whoever does
// it: the browser itself (LocalBackend: Web Workers and OPFS) or, later, a tickforge
// server the account has access to. The sections never talk to workers or sockets.
import type {
  BrowserHealth,
  CompareReport,
  ControlRequest,
  LiveState,
  Mode,
  ProgressPhase,
  RecordingEntry,
  Report,
  ReplayReport,
} from "../engine/protocol";

// A piece of work that can be abandoned before it ends.
export interface Task<T> {
  result: Promise<T>;
  cancel(): void;
}

// A research run: the inputs, wherever the run happens.
export interface ResearchJob {
  mode: Mode;
  recording: Blob;
  recordingName: string;
  config: string;
  researchConfig: string;
  holdout?: Blob;
  holdoutName?: string;
}

export interface ResearchEvents {
  // The share of a recording read in `phase`; `note` says how the work is spread
  // (" · 8 workers"), or is empty.
  progress(phase: ProgressPhase, done: number, total: number, note: string): void;
}

export interface LiveJob {
  config: string;
  symbols: string[];
  seconds: number;
  record: boolean;   // keep a recording of the run
  hidden: boolean;   // the page is in the background as the run starts
  variants?: string; // a comparison file: its scenarios run side by side on the same stream
}

export interface LiveEvents {
  started?(recording?: string): void;  // the run is on (and recorded under this name)
  // A few times a second while the run goes on.
  state(state: LiveState, elapsed: number, seconds: number, browser: BrowserHealth): void;
  finished(report: ReplayReport | CompareReport, recording?: string): void;
  failed(error: string, recording?: string): void;
}

export interface LiveRun {
  // A person's command; resolves to undefined when applied, or to the engine's reason.
  control(request: ControlRequest): Promise<string | undefined>;
  finish(): void;                     // end now as planned: the report comes to `finished`
  visibility(hidden: boolean): void;  // the page went to the background or came back
  show(index: number): void;          // which variant of a comparison the panels show
  abandon(): void;                    // end without a report (the page is closing)
}

// A live run that went on without its page (closed or reloaded) and can be picked up.
export interface PendingLive {
  job: LiveJob;
  startedUnixMs: number;
  deadlineUnixMs: number;   // the planned end; a run picked up after it just ends
  recording?: string;       // needed to continue: the run is rebuilt from it
  elsewhere: boolean;       // another tab of this browser holds the run now
}

// Market recordings kept by the backend.
export interface RecordingStore {
  available(): boolean;               // false when the backend cannot keep recordings
  list(): Promise<RecordingEntry[]>;  // newest first, with the engine's summary
  add(name: string, file: Blob): Promise<string>; // the name it is kept under
  remove(name: string): Promise<void>;
  file(name: string): Promise<File>;
}

export interface Backend {
  readonly id: "local" | "server";
  readonly title: string;             // for the reader: "This browser"
  liveSource(): string;               // where live market data comes from, for the reader
  research(job: ResearchJob, events: ResearchEvents): Task<Report>;
  // `continuing`: pick up the pending run (see pendingLive) instead of starting one.
  live(job: LiveJob, events: LiveEvents, continuing?: boolean): LiveRun;
  pendingLive(): Promise<PendingLive | undefined>;
  forgetLive(): void;                 // drop a pending run that cannot be continued
  readonly recordings: RecordingStore;
}
