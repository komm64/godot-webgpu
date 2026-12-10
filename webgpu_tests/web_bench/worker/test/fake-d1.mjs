// Tiny in-memory stand-in for the D1 API the worker uses:
// prepare(sql).bind(...args).run() / .all() / .first().
// It understands the worker's one INSERT (stores the bound row) and returns
// stored rows for SELECTs so the worker's own JS aggregation does the work.

export class FakeD1 {
  constructor(rows = []) {
    this.rows = rows;
  }

  prepare(sql) {
    return new FakeStatement(this, sql);
  }
}

class FakeStatement {
  constructor(db, sql) {
    this.db = db;
    this.sql = sql;
    this.args = [];
  }

  bind(...args) {
    this.args = args;
    return this;
  }

  async run() {
    const insert = this.sql.match(/insert\s+into\s+reports\s*\(([^)]+)\)/i);
    if (!insert) throw new Error(`fake d1: unsupported run SQL: ${this.sql}`);

    const columns = insert[1].split(",").map((name) => name.trim());
    if (columns.length !== this.args.length) {
      throw new Error(`fake d1: ${columns.length} columns, ${this.args.length} values`);
    }
    const row = {};
    columns.forEach((column, index) => {
      row[column] = this.args[index];
    });
    this.db.rows.push(row);
    return { success: true, meta: { changes: 1 } };
  }

  async all() {
    let rows = this.db.rows.slice();
    if (/complete\s*=\s*1/i.test(this.sql)) {
      rows = rows.filter((row) => Number(row.complete) === 1);
    }
    if (/order\s+by\s+ts\s+desc/i.test(this.sql)) {
      rows.sort((a, b) => b.ts - a.ts);
    }
    if (/limit\s+\?/i.test(this.sql)) {
      const limit = Number(this.args[this.args.length - 1]);
      if (Number.isFinite(limit)) rows = rows.slice(0, Math.max(0, limit));
    }
    return { results: rows };
  }

  async first() {
    const { results } = await this.all();
    return results[0] ?? null;
  }
}
