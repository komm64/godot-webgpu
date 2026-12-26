# External texture check

Imports a `GPUTexture` that the page created into `RenderingDevice` with
`texture_create_from_extension()`, samples it in a compute shader and compares
the result with the colour the page wrote. It repeats this after the page wrote
another colour, and after the RID was freed and the same texture imported again:
the page owns the texture, so freeing the RID must not destroy it. An unknown key
and a wrong format must return an empty RID; both print an engine error.

The check needs the page's `engine` constant from the default HTML shell. On
other drivers there is nothing to test and it passes at once.

It prints `ok: <name>` or `FAILED: <name>: <got> expected <expected>`, followed by
`External texture check: passed` or `External texture check: FAILED (<names>)`.
