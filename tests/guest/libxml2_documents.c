// link: $RUNTIME/libxml2.2.dylib
// The system's libxml2: trees read directly, readers, writers, XPath, SAX, HTML and errors.
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xmlreader.h>
#include <libxml/xmlschemas.h>
#include <libxml/xmlwriter.h>
#include <libxml/xpath.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char text[] = "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?>\n"
                           "<!DOCTYPE map [<!ENTITY name \"Square\">]>\n"
                           "<map version='2'><field size=\"10\">&name; \xe9</field><!-- note --><spawn x=\"1\" y=\"2\"/><spawn x=\"3\" y=\"4\"/></map>";

static void walk(xmlNode *node, int depth)
{
    for (; node; node = node->next) {
        printf("%*s%d %s", depth * 2, "", node->type, node->name ? (const char *)node->name : "-");
        if (node->type == XML_ELEMENT_NODE)
            for (xmlAttr *a = node->properties; a; a = a->next) printf(" %s=%s", a->name, a->children->content);
        if (node->type == XML_COMMENT_NODE) printf(" [%s]", node->content);
        printf("\n");
        walk(node->type == XML_ENTITY_REF_NODE ? NULL : node->children, depth + 1);
    }
}

static void element(void *context, const xmlChar *name, const xmlChar **attributes)
{
    ++*(int *)context;
    if (attributes && attributes[0]) printf("sax %s %s=%s\n", name, attributes[0], attributes[1]);
}

static void quiet(void *context, const char *format, ...) { ++*(int *)context; }

static int from_memory(void *context, char *buffer, int length)
{
    const char **at = context;
    int n = (int)strlen(*at);
    if (n > length) n = length;
    if (n > 7) n = 7;
    memcpy(buffer, *at, n);
    *at += n;
    return n;
}

static void *in_a_thread(void *context)
{
    xmlDoc *doc = xmlReadMemory("<broken>", 8, "thread.xml", NULL, XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
    xmlError *error = xmlGetLastError();
    *(int *)context = !doc && error && error->code != 0;
    return NULL;
}

int main(void)
{
    LIBXML_TEST_VERSION
    xmlDoc *doc = xmlReadMemory(text, sizeof(text) - 1, "map.xml", NULL, XML_PARSE_NOENT);
    xmlNode *root = xmlDocGetRootElement(doc);
    printf("root %s, encoding %s, children %d\n", root->name, doc->encoding, (int)xmlChildElementCount(root));
    walk(root, 0);
    xmlChar *value = xmlGetProp(root, BAD_CAST "version"), *content = xmlNodeGetContent(root->children);
    printf("version %s, content %s, %d characters\n", value, content, xmlUTF8Strlen(content));
    xmlFree(value);
    xmlFree(content);

    xmlXPathContext *paths = xmlXPathNewContext(doc);
    xmlXPathObject *found = xmlXPathEvalExpression(BAD_CAST "//spawn[@x>1]/@y", paths);
    printf("found %d: %s\n", found->nodesetval->nodeNr, found->nodesetval->nodeTab[0]->children->content);
    xmlXPathFreeObject(found);
    found = xmlXPathEvalExpression(BAD_CAST "sum(//spawn/@x) div 8", paths);
    printf("sum %.2f\n", found->floatval);
    xmlXPathFreeObject(found);
    xmlXPathFreeContext(paths);

    xmlNewChild(root, NULL, BAD_CAST "zone", BAD_CAST "a < b");
    xmlSetProp(root, BAD_CAST "version", BAD_CAST "3");
    xmlChar *out;
    int size;
    xmlDocDumpFormatMemoryEnc(doc, &out, &size, "UTF-8", 0);
    printf("%d bytes, %d\n%s", size, (int)strlen((char *)out), strstr((char *)out, "<map"));
    xmlFree(out);
    char path[] = "/tmp/libxml2_documents.XXXXXX";
    close(mkstemp(path));
    printf("saved %d\n", xmlSaveFile(path, doc) > 100);
    xmlFreeDoc(doc);
    doc = xmlParseFile(path);
    printf("read again %s\n", doc ? (const char *)xmlDocGetRootElement(doc)->name : "no");
    xmlFreeDoc(doc);
    unlink(path);

    const char *at = "<a><b n='1'/><b n='2'>text</b></a>";
    xmlTextReader *reader = xmlReaderForIO(from_memory, NULL, &at, "stream.xml", NULL, 0);
    while (xmlTextReaderRead(reader) == 1) printf("%d%s ", xmlTextReaderNodeType(reader), xmlTextReaderConstName(reader));
    printf("\n");
    xmlFreeTextReader(reader);

    xmlBuffer *buffer = xmlBufferCreate();
    xmlTextWriter *writer = xmlNewTextWriterMemory(buffer, 0);
    xmlTextWriterStartDocument(writer, NULL, "UTF-8", NULL);
    xmlTextWriterStartElement(writer, BAD_CAST "save");
    xmlTextWriterWriteFormatAttribute(writer, BAD_CAST "level", "%d of %.1f", 3, 7.5);
    xmlTextWriterWriteElement(writer, BAD_CAST "name", BAD_CAST "Q & A");
    xmlTextWriterEndDocument(writer);
    xmlFreeTextWriter(writer);
    printf("%u %s", buffer->use, buffer->content);
    xmlBufferFree(buffer);

    int elements = 0, errors = 0;
    xmlSAXHandler sax;
    memset(&sax, 0, sizeof(sax));
    sax.startElement = element;
    printf("sax %d, elements %d\n", xmlSAXUserParseMemory(&sax, &elements, "<a k='v'><b/></a>", 17), elements);

    static const char mislabelled[] = "\xef\xbb\xbf<?xml version = \"1.0\" encoding = \"UTF-16\"?>\r\n<fonts name='\xc3\xa9'><font/></fonts>";
    elements = 0;
    int result = xmlSAXUserParseMemory(&sax, &elements, mislabelled, sizeof(mislabelled) - 1);
    printf("utf-8 that says utf-16 %d, elements %d\n", result, elements);

    htmlDocPtr page = htmlReadMemory("<p>one<p>two<br>", 16, NULL, NULL, HTML_PARSE_NOERROR);
    for (xmlNode *n = xmlDocGetRootElement(page)->children->children; n; n = n->next) printf("%s ", n->name);
    printf("\n");
    xmlFreeDoc(page);

    xmlSetGenericErrorFunc(&errors, quiet);
    doc = xmlParseDoc(BAD_CAST "<a><b></a>");
    printf("broken %d, line %d, code %d, told %d\n", doc == NULL, xmlGetLastError()->line, xmlGetLastError()->code, errors > 0);

    static const char schema[] = "<xs:schema xmlns:xs='http://www.w3.org/2001/XMLSchema'><xs:element name='n' type='xs:int'/></xs:schema>";
    xmlSchemaParserCtxt *parser = xmlSchemaNewMemParserCtxt(schema, sizeof(schema) - 1);
    xmlSchema *rules = xmlSchemaParse(parser);
    xmlSchemaValidCtxt *check = xmlSchemaNewValidCtxt(rules);
    static const char *const values[] = {"<n>12</n>", "<n>twelve</n>"};
    for (int k = 0; k < 2; ++k) {
        doc = xmlParseDoc(BAD_CAST values[k]);
        printf("valid %d\n", xmlSchemaValidateDoc(check, doc) == 0);
        xmlFreeDoc(doc);
    }
    xmlSchemaFreeValidCtxt(check);
    xmlSchemaFree(rules);
    xmlSchemaFreeParserCtxt(parser);

    xmlResetLastError();
    int thread_error = 0;
    pthread_t thread;
    pthread_create(&thread, NULL, in_a_thread, &thread_error);
    pthread_join(thread, NULL);
    printf("each thread its last error: %d %d\n", thread_error, xmlGetLastError() == NULL || xmlGetLastError()->code == 0);
    xmlCleanupParser();
    return 0;
}
