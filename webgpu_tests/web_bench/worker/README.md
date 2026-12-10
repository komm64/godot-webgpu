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
