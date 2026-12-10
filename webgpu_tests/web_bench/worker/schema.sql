CREATE TABLE IF NOT EXISTS reports (
  id TEXT PRIMARY KEY,
  ts INTEGER NOT NULL,
  build TEXT,
  complete INTEGER NOT NULL DEFAULT 0,
  consent_version INTEGER,
  ua TEXT,
  browser TEXT,
  os TEXT,
  gpu_key TEXT,
  adapter_json TEXT,
  webgpu_score INTEGER,
  webgl_score INTEGER,
  ratio REAL,
  runs_json TEXT,
  logs_json TEXT,
  env_json TEXT
);

CREATE INDEX IF NOT EXISTS idx_reports_ts ON reports (ts);
CREATE INDEX IF NOT EXISTS idx_reports_gpu_key ON reports (gpu_key);
