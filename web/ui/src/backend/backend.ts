// Where the engine runs for the page. Every section asks a Backend for work and gets the
// same data back (report format v1, LiveView panels, recording summaries), whoever does
// it: the browser itself (LocalBackend: Web Workers and OPFS) or, later, a tickforge
// server the account has access to. The sections never talk to workers or sockets.
import type {
  BrowserHealth,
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
}

export interface LiveEvents {
  // A few times a second while the run goes on.
  state(state: LiveState, elapsed: number, seconds: number, browser: BrowserHealth): void;
  finished(report: ReplayReport, recording?: string): void;
  failed(error: string, recording?: string): void;
}

export interface LiveRun {
  finish(): void;                     // end now as planned: the report comes to `finished`
  visibility(hidden: boolean): void;  // the page went to the background or came back
  abandon(): void;                    // end without a report (the page is closing)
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
  live(job: LiveJob, events: LiveEvents): LiveRun;
  readonly recordings: RecordingStore;
}
