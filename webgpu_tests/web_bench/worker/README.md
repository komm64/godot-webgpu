# webgpu-bench worker

No npm dependencies. Set the D1 `database_id` printed by the first command in
`wrangler.toml`, then run the rest from this directory:

```sh
npx wrangler d1 create webgpu-bench
npx wrangler d1 execute webgpu-bench --remote --file=schema.sql
npx wrangler secret put ADMIN_KEY
npx wrangler deploy
```

Tests (from the repo root):

```sh
node --test webgpu_tests/web_bench/worker/test
```

## Report versions

`/report` accepts report v2 (WebGPU only, one total score per run, runs carry
`prep_ms` and `restarts`) and still accepts v1 (WebGPU vs WebGL2). Only the
WebGPU total is aggregated by `/stats`; v1 rows are included too.

No schema migration is needed: the old `webgl_score` and `ratio` columns stay
in `schema.sql` as nullable columns and simply receive NULL for v2 reports.
Adding a column later means running
`npx wrangler d1 execute webgpu-bench --remote --file=schema.sql` with the
matching `ALTER TABLE` (the table itself already exists, so
`CREATE TABLE IF NOT EXISTS` only covers fresh databases).
