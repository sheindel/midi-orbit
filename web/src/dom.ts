export function requiredElement<T extends Element>(
    selector: string,
    type: { new(): T },
    root: ParentNode = document,
): T {
    const element = root.querySelector(selector);
    if (!(element instanceof type)) {
        throw new Error("Missing or invalid app element: " + selector);
    }
    return element;
}
