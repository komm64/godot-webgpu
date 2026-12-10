// Entry point so `node --test <this directory>` works on Node builds that do not
// expand a directory argument themselves. The *.test.mjs files stay the source
// of truth.
import "./ua.test.mjs";
import "./report.test.mjs";
import "./routes.test.mjs";
