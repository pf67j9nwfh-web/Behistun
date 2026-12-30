/* xml2q: libxml2 directly - parse, XPath, XSLT-free; the counts NSXMLDocument depends on */
#include <stdio.h>
#include <string.h>
#include <libxml/parser.h>
#include <libxml/xpath.h>
#include <libxml/xpathInternals.h>

int main(void) {
    const char *x = "<r a='1'><i n='1'>one</i><i n='2'>two</i><g><i n='3'>four</i></g></r>";
    const char *q[] = {"//i", "/r/i", "count(//i)", "//i[@n='3']", "string(/r/@a)", "1+2", "//@n"};
    xmlDocPtr d;
    xmlXPathContextPtr ctx;
    int k;
    xmlInitParser();
    printf("libxml %s\n", xmlParserVersion);
    d = xmlReadMemory(x, (int)strlen(x), "x.xml", 0, 0);
    printf("doc %d root %s\n", d != 0, d ? (const char *)xmlDocGetRootElement(d)->name : "-");
    ctx = xmlXPathNewContext(d);
    printf("context %d\n", ctx != 0);
    for (k = 0; k < 7; k++) {
        xmlXPathObjectPtr o = xmlXPathEvalExpression((const xmlChar *)q[k], ctx);
        if (!o) {
            printf("%-14s NULL\n", q[k]);
            continue;
        }
        printf("%-14s type %d", q[k], o->type);
        if (o->type == XPATH_NODESET) printf(" nodes %d", o->nodesetval ? o->nodesetval->nodeNr : -1);
        if (o->type == XPATH_NUMBER) printf(" num %g", o->floatval);
        if (o->type == XPATH_STRING) printf(" str '%s'", o->stringval);
        printf("\n");
        xmlXPathFreeObject(o);
    }
    {
        xmlXPathCompExprPtr c = xmlXPathCompile((const xmlChar *)"//i");
        xmlXPathObjectPtr o = c ? xmlXPathCompiledEval(c, ctx) : 0;
        printf("compiled %d nodes %d\n", c != 0, o && o->nodesetval ? o->nodesetval->nodeNr : -1);
    }
    {
        xmlNodePtr n = xmlDocGetRootElement(d)->children;
        xmlXPathObjectPtr o;
        ctx->node = n;
        o = xmlXPathEvalExpression((const xmlChar *)"following-sibling::i", ctx);
        printf("relative nodes %d\n", o && o->nodesetval ? o->nodesetval->nodeNr : -1);
    }
    return 0;
}
